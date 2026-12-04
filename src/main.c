/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "agents-widget.h"
#include "bar-widgets.h"
#include "clock-widget.h"
#include "calendar-widget.h"
#include "keyboard-widget.h"
#include "keyboard-board.h"
#include "weather-widget.h"
#include "tides-widget.h"
#include "sysinfo-widget.h"
#include "network-widget.h"
#include "bluetooth-widget.h"
#include "audio-widget.h"
#include "display-widget.h"
#include "monitor-widget.h"
#include "clipboard-history.h"
#include "clipboard-panel.h"
#include "disk-speedtest-panel.h"
#include "dock-util.h"
#include "power-widget.h"
#include "tray-widget.h"
#include "menu-control.h"
#include "menu-model.h"
#include "menu-prompt.h"
#include "menu-runtime.h"
#include "version-widget.h"

#include <atom/atom.h>
#include <gio/gdesktopappinfo.h>
#include "dock-json.h"
#include <tam.h>
/* Built and tested against libtam 0.20.7 (libtam work/W36). */
#if TAM_VERSION_MAJOR == 0 && (TAM_VERSION_MINOR < 20 || \
    (TAM_VERSION_MINOR == 20 && TAM_VERSION_PATCH < 7))
#error "tam-dock needs libtam 0.20.7 or later"
#endif

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { BAR_HEIGHT = 34, MENU_WIDTH = 400, MENU_HEIGHT = 500, OVERFLOW_WIDTH = 360, OVERLAY_INSET = 34,
	SYSINFO_WIDTH = 680,
	MAX_OUTPUTS = 24, FILE_LIMIT = 262144 };
enum { GROUP_LIMIT = 32, CONTROL_LIMIT = 3 * GROUP_LIMIT, OVERFLOW_COLS = 3 };
enum { PROG_LEVELS = 2 };
/* Progressive rows keep the anchor plus this many trailing controls in
 * layout order, widest first: the status end outlives left pins, so a
 * leading widget like weather still falls into Overflow on a narrow bar.
 * The Overflow button stays flush right so the bar-end seat click lands. */
static const size_t prog_keeps[PROG_LEVELS] = { 5, 2 };

enum { HOVER_OPEN_MS = 250, EPHEMERAL_GRACE_MS = 120 };

enum panel_kind {
	PANEL_NONE,
	PANEL_GO,
	PANEL_CLOCK,
	PANEL_WEATHER,
	PANEL_TIDES,
	PANEL_AGENTS,
	PANEL_SYSINFO,
	PANEL_NETWORK,
	PANEL_BLUETOOTH,
	PANEL_AUDIO,
	PANEL_DISPLAY,
	PANEL_MONITOR,
	PANEL_TRAY,
	PANEL_POWER,
	PANEL_VERSION,
	PANEL_KEYBOARD_BOARD,
	PANEL_KIND_COUNT,
};

struct panel_control {
	atom_widget *widget;
	enum panel_kind kind;
};

/* One full row, one compact anchor, and at most one full set per
 * progressive row. */
enum { PANEL_CONTROL_LIMIT = CONTROL_LIMIT * (1 + PROG_LEVELS) + 1 + PROG_LEVELS + 3 };

struct dock {
	struct menu_prompt *prompt;
	bool revealed, frozen, centered;
	int hover_timer;
	/* Hover-open: hovering a panel widget opens its panel as an
	 * ephemeral popup with focus. A click or keypress inside pins it
	 * (menu_ephemeral clears); moving out closes it after a grace
	 * that bridges the gap between the bar and the popup. */
	bool menu_ephemeral, popup_inside;
	int hover_open_timer, hover_close_timer;
	atom_widget *hover_anchor;
	enum panel_kind hover_panel;
	struct atom_output_info output, menu_output;
	atom_widget *window, *row, *menu, *gap_left, *gap_right, *center;
	atom_widget *compact, *overflow_only, *shown;
	atom_widget *compact_button, *only_button;
	atom_widget *prog[PROG_LEVELS];
	atom_widget *prog_buttons[PROG_LEVELS];
	bool prog_kept[PROG_LEVELS][CONTROL_LIMIT];
	atom_widget *bar_anchor, *clock_anchor;
	bool keyboard_anchor_visible;
	const char *controls[CONTROL_LIMIT];
	atom_widget *control_widgets[CONTROL_LIMIT];
	bool control_displaced[CONTROL_LIMIT];
	size_t control_count, anchor_index, overflow_count;
	struct panel_control panels[PANEL_CONTROL_LIMIT];
	size_t panel_count;
	size_t weather_index;
	size_t tides_index;
	size_t agents_index;
	size_t sysinfo_index;
	size_t network_index;
	size_t bluetooth_index;
	size_t audio_index;
	size_t display_index;
	size_t monitor_index;
	size_t tray_index;
	size_t power_index;
	size_t keyboard_board_index;
	size_t notes_index, clock_index;
	atom_widget *menu_parent, *menu_body, *menu_scroller, *menu_rows;
	int menu_height;
	char *menu_route;
	atom_widget *menu_search, *menu_back;
	GPtrArray *menu_history;
};
static struct dock docks[MAX_OUTPUTS];
static struct dock desktop_menu;
static struct {
	int x, y;
	int top, bottom;
	atom_widget *above, *below, *left, *right;
	atom_widget *shields[MAX_OUTPUTS];
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count;
} desktop_go;
static dock_json *layout, *settings, *menu_data;
static struct menu_model *catalog;
static bool bottom, exclusive = true, hidden;
static const char *edge_override, *output_selection;
static char *layout_path, *settings_path, *hidden_path;
static struct stat layout_stamp, settings_stamp;
static struct dock *open_menu;
static char open_panel_id[64];
static GPtrArray *menu_callback_data;

static dock_json *member(dock_json *obj, const char *name)
{
	dock_json *value = NULL;
	dock_json_object_get_ex(obj, name, &value);
	return value;
}

static const char *string(dock_json *obj, const char *name)
{
	dock_json *value = member(obj, name);
	return dock_json_is_type(value, DOCK_JSON_STRING) ?
		dock_json_get_string(value) : "";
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

/* Open without blocking on special files and bound bytes even on a growing file. */
static dock_json *load_object(const char *path, struct stat *stamp)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat info;
	char *bytes = NULL;
	dock_json *obj = NULL;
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
	obj = dock_json_parse_n(bytes, len, 0);
	if (!dock_json_is_type(obj, DOCK_JSON_OBJECT)) {
		dock_json_put(obj);
		obj = NULL;
	}
out:
	free(bytes);
	close(fd);
	return obj;
}

static void update_bar_widgets(void *unused)
{
	(void)unused;
	bar_widgets_update();
}

static void refresh_desktop_selector(void)
{
	bar_widgets_refresh(false);
}

static void menu_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct dock *dock = data;
	if (dock == &desktop_menu) {
		for (size_t i = 0; i < desktop_go.count; i++)
			atom_del(desktop_go.shields[i]);
		memset(&desktop_go, 0, sizeof(desktop_go));
	}
	menu_prompt_finish(dock->prompt, NULL);
	g_clear_pointer(&dock->prompt, menu_prompt_free);
	dock->menu = dock->menu_parent = dock->menu_body = dock->menu_scroller = dock->menu_rows = NULL;
	dock->menu_height = 0;
	dock->clock_index = dock->weather_index = dock->tides_index = dock->agents_index =
		dock->sysinfo_index = dock->network_index = dock->bluetooth_index =
		dock->audio_index = dock->display_index = dock->monitor_index = dock->tray_index =
		dock->power_index = dock->keyboard_board_index = SIZE_MAX;
	dock->menu_search = dock->menu_back = NULL;
	g_clear_pointer(&dock->menu_route, g_free);
	g_clear_pointer(&dock->menu_history, g_ptr_array_unref);
	open_menu = NULL;
	open_panel_id[0] = '\0';
	disk_speedtest_stop();
	clipboard_panel_close();
	dock->frozen = false;
	dock->menu_ephemeral = false;
	dock->popup_inside = false;
	dock->hover_anchor = NULL;
	dock->hover_panel = PANEL_NONE;
	atom_loop_defer(atom_main_loop(), update_bar_widgets, NULL);
	g_clear_pointer(&menu_callback_data, g_ptr_array_unref);
}

static void close_menu(void)
{
	if (open_menu)
		atom_del(open_menu->menu);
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
	const bool in_session = g_getenv("TAM_PANE_SOCKET") != NULL;
	const char *argv[] = {"tam-app", "--", "/usr/bin/gtk-launch", data, NULL};
	if (tam_spawn_detached(in_session ? argv : argv + 2) != 0)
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

static void set_menu_route(struct dock *dock, const char *route);

static void run_menu_action(const char *action)
{
	const char *argv[] = {"/usr/bin/systemd-run", "--user", "--scope",
		"--quiet", "--collect", "--slice=app-graphical.slice", "--",
		"/usr/bin/bash", "-lc", action, NULL};
	if (tam_spawn_detached(argv) != 0)
		perror("tam-dock: menu action");
	close_menu();
}

static void provider_action(atom_widget *widget, void *data)
{
	(void)widget;
	run_menu_action(data);
}

static void menu_action(atom_widget *widget, void *data)
{
	(void)widget;
	const char *id = data;
	dock_json *row = member(menu_data, id);
	const char *action = string(row, "action"), *target = string(row, "target");
	if (*action) {
		run_menu_action(action);
	} else if (open_menu) {
		struct dock *dock = open_menu;
		g_ptr_array_add(dock->menu_history, g_strdup(dock->menu_route));
		set_menu_route(dock, *target ? target : id);
	}
}

static void back_action(atom_widget *widget, void *data)
{
	(void)widget;
	struct dock *dock = data;
	GPtrArray *history = dock->menu_history;
	if (history->len) {
		g_autofree char *previous = g_ptr_array_steal_index(history, history->len - 1);
		set_menu_route(dock, member(menu_data, previous) ? previous : "root");
		return;
	}
	const char *parent = string(member(menu_data, dock->menu_route), "parent");
	set_menu_route(dock, *parent ? parent : "root");
}

static void add_menu_button(atom_widget *rows, const char *id, const char *label)
{
	g_autofree char *marked = menu_runtime_checked(id) ? g_strconcat(label, " ✓", NULL) : NULL;
	atom_widget *button = atom_button_add(rows, marked ? marked : label);
	if (button) {
		char *stable_id = g_strdup(id);
		g_ptr_array_add(menu_callback_data, stable_id);
		atom_on(button, ATOM_CLICKED, menu_action, stable_id);
	}
}

static void add_start_rows(atom_widget *rows, const char *query)
{
	bool heading = false;
	dock_json_object_foreach(menu_data, id, row) {
		const char *label = string(row, "label");
		if (strcmp(string(row, "parent"), "quicklaunch") ||
		    !menu_visible(menu_data, menu_runtime_guards(), id) || !menu_matches(row, id, label, query))
			continue;
		if (!heading) {
			atom_style(atom_label_add(rows, "Quick Launch"), "heading");
			heading = true;
		}
		add_menu_button(rows, id, label);
	}
	static const char *const settings[][2] = {
		{"style.theme", "Color Palette…"},
		{"style.text-size", "Text Size…"},
		{"style.background", "Background…"},
		{"style.bar.position", "Bar Position"},
	};
	heading = false;
	for (size_t i = 0; i < G_N_ELEMENTS(settings); i++) {
		const char *id = settings[i][0], *label = settings[i][1];
		if (!menu_visible(menu_data, menu_runtime_guards(), id) ||
		    !menu_matches(member(menu_data, id), id, label, query))
			continue;
		if (!heading) {
			atom_style(atom_label_add(rows, "Settings"), "heading");
			heading = true;
		}
		add_menu_button(rows, id, label);
	}
}

static int compare_apps(gconstpointer a, gconstpointer b)
{
	int result = g_ascii_strcasecmp(g_app_info_get_display_name((GAppInfo *)a),
		g_app_info_get_display_name((GAppInfo *)b));
	return result ? result : g_strcmp0(g_app_info_get_id((GAppInfo *)a),
		g_app_info_get_id((GAppInfo *)b));
}

static void add_apps(atom_widget *rows, const char *query)
{
	GList *apps = g_list_sort(g_app_info_get_all(), compare_apps);
	for (GList *it = apps; it; it = it->next) {
		GAppInfo *app = it->data;
		const char *id = g_app_info_get_id(app);
		const char *name = g_app_info_get_display_name(app);
		if (!id || !name || !g_app_info_should_show(app))
			continue;
		GDesktopAppInfo *entry = G_IS_DESKTOP_APP_INFO(app) ? G_DESKTOP_APP_INFO(app) : NULL;
		const char *generic = entry ? g_desktop_app_info_get_generic_name(entry) : NULL;
		const char *const *keywords = entry ? g_desktop_app_info_get_keywords(entry) : NULL;
		dock_json *row = dock_json_new_object();
		dock_json *aliases = dock_json_new_array();
		if (generic)
			dock_json_array_add(aliases, dock_json_new_string(generic));
		for (size_t i = 0; keywords && keywords[i]; i++)
			dock_json_array_add(aliases, dock_json_new_string(keywords[i]));
		dock_json_object_add(row, "aliases", aliases);
		bool matches = menu_matches(row, id, name, query);
		dock_json_put(row);
		if (matches) {
			char *stable_id = g_strdup(id);
			g_ptr_array_add(menu_callback_data, stable_id);
			add_app(rows, stable_id, name);
		}
	}
	g_list_free_full(apps, g_object_unref);
}

static void add_provider_rows(atom_widget *rows, const char *provider, const char *query)
{
	if (!strcmp(provider, "apps")) {
		add_apps(rows, query);
		return;
	}
	menu_runtime_provider(provider, false);
	dock_json *entries = menu_runtime_provider_rows(provider);
	for (size_t i = 0; entries && i < dock_json_array_length(entries); i++) {
		dock_json *row = dock_json_array_get_idx(entries, i);
		const char *label = string(row, "label");
		if (!menu_matches(row, "", label, query))
			continue;
		g_autofree char *marked = dock_json_get_boolean(member(row, "checked")) ?
			g_strconcat(label, " ✓", NULL) : NULL;
		atom_widget *button = atom_button_add(rows, marked ? marked : label);
		if (button) {
			char *action = g_strdup(string(row, "action"));
			g_ptr_array_add(menu_callback_data, action);
			atom_on(button, ATOM_CLICKED, provider_action, action);
		}
	}
}

static void add_menu_rows(atom_widget *rows, const char *route, const char *query)
{
	if (!menu_data) {
		if (!strcmp(route, "apps"))
			add_apps(rows, query);
		return;
	}
	if (strcmp(route, "start") == 0) {
		add_start_rows(rows, query);
		return;
	}
	for (int descendants = 0; descendants <= (*query != 0); descendants++) {
		dock_json_object_foreach(menu_data, id, row) {
			bool child = strcmp(string(row, "parent"), route) == 0;
			if ((!descendants && !child) ||
			    (descendants && (child || !menu_descendant(menu_data, id, route))) ||
			    !menu_visible(menu_data, menu_runtime_guards(), id))
				continue;
			const char *label = string(row, "label");
			if (menu_matches(row, id, label, query))
				add_menu_button(rows, id, label);
		}
	}
	add_provider_rows(rows, string(member(menu_data, route), "provider"), query);
	if (!*query)
		return;
	dock_json_object_foreach(menu_data, id, row) {
		const char *provider = string(row, "provider");
		if (*provider && menu_descendant(menu_data, id, route) &&
		    menu_visible(menu_data, menu_runtime_guards(), id))
			add_provider_rows(rows, provider, query);
	}
}

static void rebuild_menu_rows(struct dock *dock, const char *query)
{
	if (dock->menu_rows)
		atom_del(dock->menu_rows);
	g_clear_pointer(&menu_callback_data, g_ptr_array_unref);
	menu_callback_data = g_ptr_array_new_with_free_func(g_free);
	dock->menu_rows = atom_box_add(dock->menu_scroller, ATOM_VERTICAL);
	if (!dock->menu_rows)
		return;
	g_autofree char *folded = g_utf8_casefold(query, -1);
	if (folded)
		add_menu_rows(dock->menu_rows, dock->menu_route, g_strstrip(folded));
}

static void update_menu_prompt(struct dock *dock)
{
	const char *label = string(member(menu_data, dock->menu_route), "label");
	g_autofree char *prompt = strcmp(dock->menu_route, "root") && *label ?
		g_strdup_printf("Search %s…", label) : g_strdup("Go…");
	atom_entry_placeholder_set(dock->menu_search, prompt);
}

static void menu_results_changed(void)
{
	struct dock *dock = open_menu;
	if (!dock || !dock->menu_search)
		return;
	rebuild_menu_rows(dock, atom_entry_text_get(dock->menu_search));
	/* A refreshed result may have been removed while it held focus. */
	if (!dock->menu_back || !atom_focused(dock->menu_back))
		atom_focus(dock->menu_search);
}

static void search_changed(atom_widget *entry, void *data)
{
	rebuild_menu_rows(data, atom_entry_text_get(entry));
}

static void set_menu_route(struct dock *dock, const char *route)
{
	if (!*route || (!member(menu_data, route) && strcmp(route, "start") &&
	    strcmp(route, "quicklaunch") && strcmp(route, "apps")))
		route = "root";
	char *next_route = g_strdup(route);
	g_free(dock->menu_route);
	dock->menu_route = next_route;
	route = next_route;
	atom_del(dock->menu_body);
	g_clear_pointer(&menu_callback_data, g_ptr_array_unref);
	atom_widget *col = atom_box_add(dock->menu_parent, ATOM_VERTICAL);
	if (!col) {
		close_menu();
		return;
	}
	dock->menu_body = col;
	atom_expand(col, 1, 1);
	atom_box_padding_set(col, 8);
	atom_box_spacing_set(col, 4);
	dock->menu_back = NULL;
	if (strcmp(route, "root")) {
		dock->menu_back = atom_button_add(col, "Go back");
		atom_on(dock->menu_back, ATOM_CLICKED, back_action, dock);
	}
	atom_widget *search = atom_entry_add(col);
	if (!search) {
		close_menu();
		return;
	}
	dock->menu_search = search;
	update_menu_prompt(dock);
	atom_on(search, ATOM_CHANGED, search_changed, dock);
	atom_focus(search);
	dock->menu_scroller = atom_scroller_add(col);
	if (!dock->menu_scroller) {
		close_menu();
		return;
	}
	dock->menu_rows = NULL;
	atom_expand(dock->menu_scroller, 1, 1);
	menu_runtime_provider(string(member(menu_data, route), "provider"), true);
	rebuild_menu_rows(dock, "");
	if (dock->menu_parent == dock->menu)
		atom_layer_popup_grow_height(dock->menu);
}

static void refresh_catalog(void)
{
	if (!menu_model_refresh(catalog))
		return;
	menu_data = menu_model_rows(catalog);
	menu_runtime_catalog(menu_data);
	if (!open_menu || !open_menu->menu_search)
		return;
	if (member(menu_data, open_menu->menu_route)) {
		update_menu_prompt(open_menu);
		menu_results_changed();
	} else {
		g_autofree char *query = g_strdup(atom_entry_text_get(open_menu->menu_search));
		set_menu_route(open_menu, "root");
		if (open_menu && *query) {
			atom_entry_text_set(open_menu->menu_search, query);
			menu_results_changed();
		}
	}
}

static bool register_menu(struct dock *dock)
{
	if (!dock->menu)
		return false;
	if (atom_on(dock->menu, ATOM_DESTROY, menu_destroyed, dock) != 0) {
		atom_del(dock->menu);
		dock->menu = NULL;
		return false;
	}
	/* A resize can remove the old popup before the periodic output
	 * refresh. Snapshot the current mode for the popup opened next. */
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count = atom_outputs(outputs, MAX_OUTPUTS);
	dock->clock_index = dock->weather_index = dock->tides_index = dock->agents_index =
		dock->sysinfo_index = dock->network_index = dock->bluetooth_index =
		dock->audio_index = dock->display_index = dock->monitor_index = dock->tray_index =
		dock->power_index = dock->keyboard_board_index = SIZE_MAX;
	dock->menu_output = dock->output;
	for (size_t i = 0; i < count; i++)
		if (outputs[i].id == dock->output.id) {
			dock->menu_output = outputs[i];
			break;
		}
	open_menu = dock;
	dock->frozen = true;
	dock->menu_parent = dock->menu;
	dock->menu_history = g_ptr_array_new_with_free_func(g_free);
	menu_runtime_evaluate();
	if (atom_win_key(dock->menu, 0, ATOM_KEY_ESC, close_action, NULL) != 0) {
		close_menu();
		return false;
	}
	return true;
}

static void bar_widget_hover(atom_widget *window, atom_widget *hover, void *data);
static void popup_hover(atom_widget *window, bool inside, void *data);
static void popup_pinned(atom_widget *hit, int x, int y, void *data);
static bool popup_key_filter(atom_widget *window, uint32_t code,
	unsigned mods, const char *keysym, bool pressed, void *data);
static bool hover_close_fire(void *data);

static bool open_popup_sized(struct dock *dock, atom_widget *anchor,
	const struct atom_rect *rect, int width, bool ephemeral)
{
	close_menu();
	dock->menu = atom_layer_popup_add(anchor, rect, width, MENU_HEIGHT);
	if (!register_menu(dock))
		return false;
	if (ephemeral) {
		dock->menu_ephemeral = true;
		dock->popup_inside = false;
		atom_win_hover_set(dock->menu, popup_hover, dock);
		atom_win_click_set(dock->menu, popup_pinned, dock);
		atom_win_key_filter_set(dock->menu, popup_key_filter, dock);
	}
	return true;
}

static void fit_popup(struct dock *dock, int preferred_width)
{
	if (!dock || !dock->menu)
		return;
	if (dock->menu_parent == dock->menu)
		atom_layer_popup_fit(dock->menu, preferred_width);
}

static bool open_popup(struct dock *dock, atom_widget *anchor,
	const struct atom_rect *rect, bool ephemeral)
{
	return open_popup_sized(dock, anchor, rect, MENU_WIDTH, ephemeral);
}

static bool overlay_press(atom_widget *hit, int x, int y, void *data)
{
	(void)x;
	(void)y;
	struct dock *dock = data;
	for (atom_widget *node = hit; node; node = atom_parent(node))
		if (node == dock->menu_parent)
			return false;
	close_menu();
	return true;
}

static struct dock *find_dock(const char *output)
{
	struct dock *dock = NULL;
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		if (docks[i].window && (!*output || strcmp(docks[i].output.name, output) == 0)) {
			dock = &docks[i];
			break;
		}
	}
	return dock;
}

static bool open_overlay(struct dock *dock)
{
	dock->menu = atom_layer_add("org.tamlinux.dock.menu", dock->output.id,
		ATOM_LAYER_OVERLAY, ATOM_ANCHOR_TOP | ATOM_ANCHOR_BOTTOM |
		ATOM_ANCHOR_LEFT | ATOM_ANCHOR_RIGHT, 0, 0);
	if (!register_menu(dock))
		return false;
	if (atom_layer_alpha_enable(dock->menu) != 0) {
		close_menu();
		return false;
	}
	atom_style(dock->menu, "dock-menu-overlay");
	atom_layer_exclusive_zone_set(dock->menu, -1);
	atom_layer_keyboard_set(dock->menu, true);
	atom_win_press_set(dock->menu, overlay_press, dock);

	return true;
}

static void desktop_surface_closed(atom_widget *widget, void *data)
{
	(void)widget;
	(void)data;
	if (open_menu == &desktop_menu)
		close_menu();
}

static bool desktop_press(atom_widget *hit, int x, int y,
	enum atom_pointer_button button, void *data)
{
	(void)button;
	return overlay_press(hit, x, y, data);
}

static atom_widget *desktop_box(atom_widget *parent, enum atom_orient orientation)
{
	atom_widget *box = atom_box_add(parent, orientation);
	atom_box_padding_set(box, 0);
	atom_box_spacing_set(box, 0);
	atom_style(box, "dock-prompt-layout");
	return box;
}

static int catalog_height(struct dock *dock, int width, int available, int scale)
{
	int height = atom_widget_content_height(dock->menu_body,
		atom_widget_px(dock->menu, width));
	int logical_height = (int)(((int64_t)height * 1200 + scale - 1) / scale);
	dock->menu_height = MAX(dock->menu_height, MAX(MENU_HEIGHT, logical_height));
	return MIN(dock->menu_height, available);
}

static void prepare_catalog_overlay(atom_widget *win, int inner_width, void *data)
{
	struct dock *dock = data;
	struct atom_rect geometry = atom_geometry(win);
	int padding = (geometry.w - inner_width) / 2;
	int scale = atom_widget_px(win, 1200);
	if (scale <= 0 || inner_width <= 0)
		return;
	int width = (int)((int64_t)inner_width * 1200 / scale);
	int available = MAX(0, (int)((int64_t)(geometry.h - 2 * padding) * 1200 / scale));
	int height = catalog_height(dock, MIN(MENU_WIDTH, width), available, scale);
	atom_min_size(dock->menu_parent, MENU_WIDTH, height);
}

static void prepare_desktop_go(atom_widget *win, int inner_width, void *data)
{
	(void)data;
	int scaled = atom_widget_px(win, 1200);
	if (scaled <= 0)
		return;
	int width = (int)(((long)inner_width * 1200 + scaled / 2) / scaled);
	int height = (int)(((long)atom_geometry(win).h * 1200 + scaled / 2) / scaled);
	int top = MIN(desktop_go.top, MAX(0, height - 1));
	int end = MAX(top + 1, height - desktop_go.bottom);
	int menu_width = MIN(MENU_WIDTH, width);
	int menu_height = catalog_height(&desktop_menu, menu_width, end - top, scaled);
	int x = CLAMP(desktop_go.x, 0, width - menu_width);
	int y = CLAMP(desktop_go.y, top, end - menu_height);
	atom_min_size(desktop_go.left, x, 0);
	atom_min_size(desktop_go.right, width - x - menu_width, 0);
	atom_min_size(desktop_go.above, 0, y);
	atom_min_size(desktop_go.below, 0, height - y - menu_height);
}

static bool desktop_go_layout(atom_widget *win)
{
	atom_widget *col = desktop_box(win, ATOM_VERTICAL);
	desktop_go.above = desktop_box(col, ATOM_VERTICAL);
	atom_widget *row = desktop_box(col, ATOM_HORIZONTAL);
	desktop_go.below = desktop_box(col, ATOM_VERTICAL);
	desktop_go.left = desktop_box(row, ATOM_VERTICAL);
	atom_widget *card = atom_box_add(row, ATOM_VERTICAL);
	desktop_go.right = desktop_box(row, ATOM_VERTICAL);
	if (!col || !row || !card || !desktop_go.above || !desktop_go.below ||
	    !desktop_go.left || !desktop_go.right)
		return false;
	atom_style(card, "card");
	atom_box_padding_set(card, 0);
	atom_expand(col, 1, 1);
	atom_expand(row, 1, 1);
	atom_expand(card, 1, 1);
	desktop_menu.menu_parent = card;
	atom_win_prepare_layout_set(win, prepare_desktop_go, NULL);
	return true;
}

static atom_widget *desktop_surface(uint32_t output, bool keyboard)
{
	unsigned anchors = ATOM_ANCHOR_TOP | ATOM_ANCHOR_BOTTOM |
		ATOM_ANCHOR_LEFT | ATOM_ANCHOR_RIGHT;
	atom_widget *win = atom_layer_add(keyboard ? "org.tamlinux.dock.go" :
		"org.tamlinux.dock.go-dismiss", output, ATOM_LAYER_OVERLAY, anchors, 0, 0);
	if (!win)
		return NULL;
	if (atom_layer_alpha_enable(win) != 0 ||
	    atom_on(win, ATOM_CLOSE, desktop_surface_closed, NULL) != 0) {
		atom_del(win);
		return NULL;
	}
	atom_style(win, "dock-desktop-go");
	atom_layer_exclusive_zone_set(win, -1);
	atom_layer_keyboard_set(win, keyboard);
	atom_win_button_press_set(win, desktop_press, &desktop_menu);
	return win;
}

static void desktop_go_click(const char *output, int x, int y)
{
	if (!output) {
		desktop_surface_closed(NULL, NULL);
		return;
	}
	if (open_menu) {
		close_menu();
		return;
	}
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count = atom_outputs(outputs, MAX_OUTPUTS);
	size_t clicked = 0;
	while (clicked < count && strcmp(output, outputs[clicked].name))
		clicked++;
	if (clicked == count)
		return;
	refresh_catalog();
	desktop_menu.output = outputs[clicked];
	desktop_menu.menu = desktop_surface(outputs[clicked].id, true);
	if (!register_menu(&desktop_menu))
		return;
	desktop_go.x = x;
	desktop_go.y = y;
	if (find_dock(output)) {
		desktop_go.top = bottom ? 0 : BAR_HEIGHT;
		desktop_go.bottom = bottom ? BAR_HEIGHT : 0;
	}
	desktop_go.count = count;
	memcpy(desktop_go.outputs, outputs, count * sizeof(outputs[0]));
	for (size_t i = 0; i < count; i++) {
		if (i == clicked)
			continue;
		desktop_go.shields[i] = desktop_surface(outputs[i].id, false);
		if (!desktop_go.shields[i]) {
			close_menu();
			return;
		}
	}
	if (!desktop_go_layout(desktop_menu.menu)) {
		close_menu();
		return;
	}
	set_menu_route(&desktop_menu, "root");
}

static bool open_menu_route_mode(const char *input, const char *focused,
	const char *pointer, bool allow_toggle)
{
	if (open_menu) {
		close_menu();
		if (allow_toggle)
			return true;
	}
	refresh_catalog();
	bool pointer_mode = input && strcmp(input, "pointer") == 0;
	const char *route = menu_resolve(menu_data, pointer_mode ? "root" : input);
	const char *target = string(member(menu_data, route), "target");
	const char *action = string(member(menu_data, route), "action");
	if (*action) {
		run_menu_action(action);
		return true;
	}
	if (*target)
		route = target;
	const char *output = (pointer_mode || !strcmp(route, "start")) ? pointer : focused;
	struct dock *dock = find_dock(output);
	if (!dock || !open_overlay(dock))
		return false;
	atom_widget *card = atom_box_add(dock->menu, ATOM_VERTICAL);
	if (!card) {
		close_menu();
		return false;
	}
	atom_style(card, "card");
	atom_box_padding_set(card, 0);
	atom_min_size(card, MENU_WIDTH, 0);
	atom_expand(card, 1, 1);
	atom_align(card, ATOM_CENTER, bottom ? ATOM_END : ATOM_START);
	dock->menu_parent = card;
	atom_win_prepare_layout_set(dock->menu, prepare_catalog_overlay, dock);
	set_menu_route(dock, route);
	return open_menu == dock;
}

static bool handle_menu_cmd(const char *verb, const char *route,
	const char *focused, const char *pointer, char *reply, size_t reply_size)
{
	if (!verb)
		return false;
	if (strcmp(verb, "ping") == 0) {
		g_strlcpy(reply, "ok", reply_size);
		return true;
	}
	if (strcmp(verb, "refresh") == 0) {
		refresh_catalog();
		g_strlcpy(reply, "ok", reply_size);
		return true;
	}
	if (strcmp(verb, "status") == 0) {
		refresh_catalog();
		size_t rows = menu_data && dock_json_is_type(menu_data, DOCK_JSON_OBJECT) ?
			(size_t)dock_json_object_length(menu_data) : 0;
		snprintf(reply, reply_size, "rows=%zu owner=tam-dock", rows);
		return true;
	}
	if (strcmp(verb, "toggle") == 0) {
		bool ok = open_menu_route_mode(route, focused, pointer, true);
		if (ok)
			g_strlcpy(reply, "ok", reply_size);
		return ok;
	}
	if (strcmp(verb, "summon") == 0) {
		bool ok = open_menu_route_mode(route, focused, pointer, false);
		if (ok)
			g_strlcpy(reply, "ok", reply_size);
		return ok;
	}
	return false;
}

static bool open_prompt_menu(dock_json *payload, const char *focused)
{
	struct dock *dock = find_dock(focused);
	if (!dock)
		return false;
	struct menu_prompt *prompt = menu_prompt_new(payload, open_menu ? open_menu->prompt : NULL);
	if (!prompt)
		return false;
	close_menu();
	if (!open_overlay(dock)) {
		menu_prompt_free(prompt);
		return false;
	}
	dock->prompt = prompt;
	if (!menu_prompt_show(prompt, dock->menu, &dock->menu_parent, bottom, OVERLAY_INSET)) {
		close_menu();
		return false;
	}
	return true;
}

static void show_go(atom_widget *widget, void *data)
{
	(void)widget;
	struct dock *dock = data;
	set_menu_route(dock, "");
}

static GDesktopAppInfo *pin_info(const char *id);

static const char recording_route[] = "trigger.capture.screenrecord";

static void show_recording(atom_widget *widget, void *data)
{
	(void)widget;
	struct dock *dock = data;
	if (open_menu == dock && member(menu_data, recording_route))
		set_menu_route(dock, recording_route);
}

static void show_overflow(struct dock *dock, size_t focus_index);

static void back_from_notes(atom_widget *widget, void *data)
{
	(void)widget;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->notes_index);
}

static int version_notes_width(const struct dock *dock)
{
	const struct atom_output_info *out = dock && dock->menu_output.width > 0 ?
		&dock->menu_output : (dock ? &dock->output : NULL);
	int avail_w = 0, avail_h = 0;
	if (out && out->width > 0 && out->height > 0) {
		int sc = out->scale > 0 ? out->scale : 1;
		avail_w = out->width / sc;
		avail_h = MAX(200, out->height / sc - BAR_HEIGHT - 24);
	}
	return version_notes_preferred_width(avail_w, avail_h);
}

static void show_overflow_notes(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->notes_index = GPOINTER_TO_UINT(atom_data_get(button));
	atom_del(dock->menu_body);
	atom_widget *col = atom_box_add(dock->menu, ATOM_VERTICAL);
	dock->menu_body = col;
	if (col)
		atom_expand(col, 1, 1);
	atom_box_padding_set(col, 8);
	atom_box_spacing_set(col, 4);
	atom_widget *back = col ? atom_button_add(col, "Back to Overflow") : NULL;
	if (!back || atom_on(back, ATOM_CLICKED, back_from_notes, dock) != 0 ||
	    !version_notes_panel(col)) {
		close_menu();
		return;
	}
	fit_popup(dock, version_notes_width(dock));
	atom_focus(back);
}

static void show_bar_notes(atom_widget *button, void *data)
{
	(void)data;
	g_autofree char *notes = version_widget_notes();
	atom_tooltip_show(button, notes);
}

static dock_json *clock_entry(void);
static void update_clock(void);
static void refresh_settings(void);

/* Write fred.clock settings. values is borrowed; NULL cycles the format. */
static bool save_clock_settings(dock_json *values)
{
	if (!settings_path)
		return false;
	/* Read the current document again so another widget's edit is retained. */
	struct stat stamp = {0};
	dock_json *latest = load_object(settings_path, &stamp);
	dock_json *version = member(latest, "version");
	dock_json *entries = member(latest, "entries");
	bool valid = dock_json_is_type(version, DOCK_JSON_INT) &&
		dock_json_get_int(version) == 1 && dock_json_is_type(entries, DOCK_JSON_OBJECT);
	struct stat current;
	bool absent = !latest && lstat(settings_path, &current) < 0 && errno == ENOENT;
	bool unchanged = valid && stat(settings_path, &current) == 0 && same_file(&stamp, &current);
	bool saved = false;
	if (absent || unchanged) {
		if (absent) {
			g_autofree char *dir = g_path_get_dirname(settings_path);
			absent = tam_fs_mkdir_p(dir, 0700);
		}
		if (absent || unchanged)
			saved = values ? clock_save_settings(settings_path, latest, values) :
				clock_save_format(settings_path, latest,
					clock_next_format(member(entries, "fred.clock")));
	}
	dock_json_put(latest);
	if (saved) {
		refresh_settings();
		update_clock();
	}
	return saved;
}

static bool cycle_clock(void)
{
	return save_clock_settings(NULL);
}

static atom_widget *replace_popup_body(struct dock *dock)
{
	atom_del(dock->menu_body);
	atom_widget *host = dock->menu_parent ? dock->menu_parent : dock->menu;
	atom_widget *col = atom_box_add(host, ATOM_VERTICAL);
	dock->menu_body = col;
	atom_box_padding_set(col, 8);
	atom_box_spacing_set(col, 4);
	return col;
}

static void back_to_clock_actions(atom_widget *button, void *data);
static void back_to_clock_row(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->clock_index);
}

static atom_widget *clock_action(atom_widget *col, const char *text, atom_cb cb, struct dock *dock)
{
	atom_widget *button = atom_button_add(col, text);
	return button && atom_on(button, ATOM_CLICKED, cb, dock) == 0 ? button : NULL;
}

static void show_clock_page(struct dock *dock, bool timezone)
{
	atom_widget *col = replace_popup_body(dock);
	/* Fill the popup, so the calendar's scroller reaches its bottom. */
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->clock_index != SIZE_MAX)
		clock_action(col, "Back to Clock", back_to_clock_actions, dock);
	atom_widget *page = col ? atom_box_add(col, ATOM_VERTICAL) : NULL;
	if (page)
		atom_expand(page, 1, 1);
	if (!page || !(timezone ? clock_timezone(page) :
	    clock_agenda(page, clock_entry(), save_clock_settings, close_menu)))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_calendar(atom_widget *button, void *data)
{
	(void)button;
	show_clock_page(data, false);
}

static void overflow_timezone(atom_widget *button, void *data)
{
	(void)button;
	show_clock_page(data, true);
}

static void overflow_cycle(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	if (!cycle_clock() && open_menu == dock)
		atom_label_add(dock->menu_body, "Could not save clock format");
	else if (open_menu == dock)
		back_to_clock_row(NULL, dock);
}

static void back_to_clock_actions(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_widget *col = replace_popup_body(dock);
	if (!col) {
		close_menu();
		return;
	}
	clock_action(col, "Back to Overflow", back_to_clock_row, dock);
	atom_widget *calendar = clock_action(col, "Calendar", overflow_calendar, dock);
	clock_action(col, "Cycle format", overflow_cycle, dock);
	clock_action(col, "Set timezone", overflow_timezone, dock);
	atom_focus(calendar);
}

static void overflow_clock(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->clock_index = GPOINTER_TO_UINT(atom_data_get(button));
	back_to_clock_actions(NULL, dock);
}

static void back_from_weather(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->weather_index);
}

static void show_weather(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->weather_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_weather, dock);
	}
	if (!col || !weather_panel(col, close_menu))
		close_menu();
	else {
		fit_popup(dock, 540);
		weather_refresh();
	}
}

static void overflow_weather(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->weather_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_weather(dock);
}

static void back_from_tides(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->tides_index);
}

static void show_tides(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->tides_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_tides, dock);
	}
	if (!col || !tides_panel(col))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_tides(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->tides_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_tides(dock);
}

static void back_from_agents(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->agents_index);
}

static void show_agents(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->agents_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_agents, dock);
	}
	if (!col || !agents_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_agents(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->agents_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_agents(dock);
}

static void back_from_sysinfo(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->sysinfo_index);
}

static void show_sysinfo(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->sysinfo_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_sysinfo, dock);
	}
	if (!col || !sysinfo_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, SYSINFO_WIDTH);
}

static void overflow_sysinfo(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->sysinfo_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_sysinfo(dock);
}

static void back_from_network(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->network_index);
}

static void show_network(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->network_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_network, dock);
	}
	if (!col || !network_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_network(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->network_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_network(dock);
}

static void back_from_bluetooth(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->bluetooth_index);
}

static void show_bluetooth(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->bluetooth_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_bluetooth, dock);
	}
	if (!col || !bluetooth_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_bluetooth(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->bluetooth_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_bluetooth(dock);
}

static void back_from_audio(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->audio_index);
}

static void show_audio(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->audio_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_audio, dock);
	}
	if (!col || !audio_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_audio(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->audio_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_audio(dock);
}

static void back_from_monitor(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->monitor_index);
}

static void show_monitor(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->monitor_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_monitor, dock);
	}
	if (!col || !monitor_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, 0);
}

static void overflow_monitor(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->monitor_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_monitor(dock);
}

static void back_from_display(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->display_index);
}

static void show_display(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->display_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_display, dock);
	}
	if (!col || !display_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_display(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->display_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_display(dock);
}

static void back_from_tray(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->tray_index);
}

static void show_tray(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->tray_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_tray, dock);
	}
	if (!col || !tray_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void show_tray_menu(struct dock *dock, size_t index)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->tray_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_tray, dock);
	}
	if (!col || !tray_menu_panel(col, close_menu, index))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_tray(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->tray_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_tray(dock);
}

static void back_from_power(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->power_index);
}

static void show_power(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->power_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_power, dock);
	}
	if (!col || !power_panel(col, close_menu))
		close_menu();
	else
		fit_popup(dock, MENU_WIDTH);
}

static void overflow_power(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->power_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_power(dock);
}

static bool tray_open_popup(void *data, atom_widget *anchor, int x)
{
	struct dock *dock = data;
	struct atom_rect rect = {x, 0, 1, BAR_HEIGHT};
	return open_popup(dock, anchor, &rect, false);
}

static void tray_ui_show(void *data)
{
	show_tray(data);
}

static void tray_ui_menu(void *data, size_t index)
{
	show_tray_menu(data, index);
}

static void back_from_keyboard_board(atom_widget *button, void *data)
{
	(void)button;
	struct dock *dock = data;
	atom_del(dock->menu_body);
	show_overflow(dock, dock->keyboard_board_index);
}

static void show_keyboard_board(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (col && dock->keyboard_board_index != SIZE_MAX) {
		atom_widget *back = atom_button_add(col, "Back to Overflow");
		atom_on(back, ATOM_CLICKED, back_from_keyboard_board, dock);
	}
	if (!col || !keyboard_board_panel(col, dock->menu, close_menu))
		close_menu();
	else
		fit_popup(dock, 0);
}

static void overflow_keyboard_board(atom_widget *button, void *data)
{
	struct dock *dock = data;
	dock->keyboard_board_index = GPOINTER_TO_UINT(atom_data_get(button));
	show_keyboard_board(dock);
}

static atom_widget *register_panel(struct dock *dock, atom_widget *widget,
	enum panel_kind kind)
{
	if (dock->panel_count == PANEL_CONTROL_LIMIT) {
		atom_del(widget);
		return NULL;
	}
	dock->panels[dock->panel_count++] = (struct panel_control){widget, kind};
	return widget;
}

static atom_widget *keyboard_explorer_add(struct dock *dock, atom_widget *parent)
{
	atom_widget *button = atom_button_add(parent, "\xf3\xb0\x8c\x8c"); /* 󰌌 */
	if (button) {
		atom_style(button, "flat");
		return register_panel(dock, button, PANEL_KEYBOARD_BOARD);
	}
	return button;
}

static bool control_wanted(struct dock *dock, size_t index)
{
	const char *id = dock->controls[index];
	if (!strcmp(id, BLUETOOTH_ID))
		return bluetooth_visible();
	if (!strcmp(id, AGENTS_ID))
		return agents_visible();
	if (!strcmp(id, KEYBOARD_LAYOUT_ID))
		return keyboard_layout_visible();
	if (!strcmp(id, TRAY_ID))
		return tray_visible();
	if (!strcmp(id, POWER_ID))
		return power_visible();
	return true;
}

static const char *overflow_glyph_for(const char *id)
{
	if (!strcmp(id, "fred.clock"))
		return "\xf3\xb0\xa5\x94"; /* 󰥔 */
	if (!strcmp(id, WEATHER_ID))
		return "\xf3\xb0\x8c\x99"; /* 󰌙 */
	if (!strcmp(id, TIDES_ID))
		return "\xf3\xb0\x8e\x8c"; /* 󰎌 */
	if (!strcmp(id, AGENTS_ID))
		return AGENTS_GLYPH;
	if (!strcmp(id, SYSINFO_ID))
		return SYSINFO_GLYPH;
	if (!strcmp(id, NETWORK_ID))
		return network_label();
	if (!strcmp(id, BLUETOOTH_ID))
		return bluetooth_label();
	if (!strcmp(id, AUDIO_ID))
		return audio_label();
	if (!strcmp(id, DISPLAY_ID) || !strcmp(id, "fred.monitor"))
		return display_label();
	if (!strcmp(id, TRAY_ID))
		return tray_label();
	if (!strcmp(id, POWER_ID))
		return power_label();
	if (!strcmp(id, KEYBOARD_LAYOUT_ID))
		return "\xf3\xb0\x8c\x8c"; /* 󰌌 */
	if (!strcmp(id, KEYBOARD_EXPLORER_ID))
		return "\xf3\xb0\x8c\x8c"; /* 󰌌 */
	if (!strcmp(id, "fred.tamversion"))
		return "\xf3\xb0\x8f\x9b"; /* 󰏛 */
	if (!strcmp(id, "fred.workspaces") || !strcmp(id, "tamlinux.indicators"))
		return "\xf3\xb0\x82\x95"; /* 󰂕 */
	return "\xf3\xb0\x84\x9a"; /* 󰄚 */
}

static atom_widget *overflow_tile_add(atom_widget *cell, const char *glyph,
	const char *title, atom_cb cb, void *data)
{
	atom_box_padding_set(cell, 6);
	atom_box_spacing_set(cell, 2);
	atom_widget *button = atom_button_add(cell, glyph);
	if (!button || (cb && atom_on(button, ATOM_CLICKED, cb, data) != 0)) {
		atom_del(button);
		return NULL;
	}
	atom_style(button, "flat");
	atom_min_size(button, 64, 48);
	atom_expand(button, 1, 0);
	if (title && *title) {
		atom_widget *label = atom_label_add(cell, title);
		atom_style(label, "small");
	}
	return button;
}

static atom_widget *overflow_cell(atom_widget *table, size_t slot)
{
	return atom_table_cell_add(table, slot % OVERFLOW_COLS, slot / OVERFLOW_COLS, 1, 1);
}

static void overflow_focus_tile(atom_widget *button, size_t index, size_t focus_index)
{
	if (!button)
		return;
	atom_data_set(button, GUINT_TO_POINTER((unsigned)index));
	if (index == focus_index)
		atom_focus(button);
}

/* True when control index already has a bar button in the shown row, so
 * the Overflow grid lists only the displaced controls. */
static bool control_shown(struct dock *dock, size_t index)
{
	if (dock->shown == dock->compact && index == dock->anchor_index)
		return true;
	for (size_t l = 0; l < PROG_LEVELS; l++)
		if (dock->shown == dock->prog[l] && dock->prog_kept[l][index])
			return true;
	return false;
}

static bool prog_overflow_hit(struct dock *dock, atom_widget *hit)
{
	for (size_t l = 0; l < PROG_LEVELS; l++)
		if (hit == dock->prog_buttons[l])
			return true;
	return false;
}

static void show_overflow(struct dock *dock, size_t focus_index)
{
	size_t tiles = 0;
	for (size_t i = 0; i < dock->control_count; i++) {
		if (control_shown(dock, i))
			continue;
		if (control_wanted(dock, i))
			tiles++;
	}
	size_t grid_rows = tiles ? (tiles + OVERFLOW_COLS - 1) / OVERFLOW_COLS : 1;

	atom_widget *col = atom_box_add(dock->menu, ATOM_VERTICAL);
	dock->menu_body = col;
	atom_box_padding_set(col, 8);
	atom_box_spacing_set(col, 8);
	atom_widget *go = atom_button_add(col, "Go");
	atom_widget *scroller = atom_scroller_add(col);
	atom_widget *table = atom_table_add(scroller, OVERFLOW_COLS, grid_rows);
	if (!go || !table || atom_on(go, ATOM_CLICKED, show_go, dock) != 0) {
		close_menu();
		return;
	}
	atom_focus(go);
	atom_expand(go, 1, 0);
	atom_expand(scroller, 1, 1);
	atom_table_spacing_set(table, 4, 8);
	for (size_t c = 0; c < OVERFLOW_COLS; c++)
		atom_table_column_expand_set(table, c, 1);

	size_t slot = 0;
	for (size_t i = 0; i < dock->control_count; i++) {
		if (control_shown(dock, i))
			continue;
		if (!control_wanted(dock, i))
			continue;
		const char *id = dock->controls[i];
		atom_widget *cell = overflow_cell(table, slot++);
		if (!cell)
			continue;
		atom_widget *button = NULL;
		if (!strcmp(id, "fred.clock")) {
			button = overflow_tile_add(cell, overflow_glyph_for(id),
				clock_label(), overflow_clock, dock);
		} else if (!strcmp(id, WEATHER_ID)) {
			button = overflow_tile_add(cell, overflow_glyph_for(id),
				"Weather", overflow_weather, dock);
		} else if (!strcmp(id, TIDES_ID)) {
			button = overflow_tile_add(cell, overflow_glyph_for(id),
				"Tides", overflow_tides, dock);
		} else if (!strcmp(id, AGENTS_ID)) {
			button = overflow_tile_add(cell, AGENTS_GLYPH, "Agents",
				overflow_agents, dock);
		} else if (!strcmp(id, SYSINFO_ID)) {
			button = overflow_tile_add(cell, SYSINFO_GLYPH, "System",
				overflow_sysinfo, dock);
		} else if (!strcmp(id, NETWORK_ID)) {
			button = overflow_tile_add(cell, network_label(), "Network",
				overflow_network, dock);
		} else if (!strcmp(id, BLUETOOTH_ID)) {
			button = overflow_tile_add(cell, bluetooth_label(), "Bluetooth",
				overflow_bluetooth, dock);
		} else if (!strcmp(id, AUDIO_ID)) {
			button = overflow_tile_add(cell, audio_label(), "Audio",
				overflow_audio, dock);
		} else if (!strcmp(id, DISPLAY_ID)) {
			button = overflow_tile_add(cell, display_label(), "Display",
				overflow_display, dock);
		} else if (!strcmp(id, MONITOR_ID)) {
			button = overflow_tile_add(cell, monitor_label(), "Monitors",
				overflow_monitor, dock);
		} else if (!strcmp(id, TRAY_ID)) {
			button = overflow_tile_add(cell, tray_label(), "Tray",
				overflow_tray, dock);
		} else if (!strcmp(id, POWER_ID)) {
			button = overflow_tile_add(cell, power_label(), "Power",
				overflow_power, dock);
		} else if (!strcmp(id, KEYBOARD_LAYOUT_ID)) {
			button = keyboard_layout_add(cell, true);
		} else if (!strcmp(id, KEYBOARD_EXPLORER_ID)) {
			button = overflow_tile_add(cell, overflow_glyph_for(id), "Keyboard",
				overflow_keyboard_board, dock);
		} else if (!strcmp(id, "fred.tamversion")) {
			button = overflow_tile_add(cell, overflow_glyph_for(id), "Version",
				show_overflow_notes, dock);
		} else if (bar_widgets_supported(id)) {
			bar_widgets_add(cell, id, dock->output.name, NULL, NULL,
				show_recording, dock);
		} else {
			GDesktopAppInfo *app = pin_info(id);
			if (app) {
				const char *name = g_app_info_get_display_name(G_APP_INFO(app));
				button = overflow_tile_add(cell, overflow_glyph_for(id), name,
					desktop_launch, (void *)(id + 4));
				g_object_unref(app);
			}
		}
		overflow_focus_tile(button, i, focus_index);
	}
}

/* Popups grow rightward from the anchor's left edge, so start the anchor
 * half a popup left of the widget's center. The compositor slides it back
 * on screen near an output edge. Coordinates are logical pixels. */
static const struct atom_rect *centered_under(atom_widget *widget, int fallback_x)
{
	static struct atom_rect rect;
	struct atom_rect area = atom_geometry(widget);
	int per_thousand = atom_widget_px(widget, 1000);
	int center = per_thousand > 0 && area.w > 0 ?
		(int)(((long)area.x + area.w / 2) * 1000 / per_thousand) : fallback_x;
	rect = (struct atom_rect){ MAX(center - MENU_WIDTH / 2, 0), 0, 1, BAR_HEIGHT };
	return &rect;
}

static struct panel_control hit_panel_widget(const struct dock *dock, atom_widget *hit)
{
	for (atom_widget *node = hit; node != NULL; node = atom_parent(node))
		for (size_t i = 0; i < dock->panel_count; i++)
			if (node == dock->panels[i].widget)
				return dock->panels[i];
	return (struct panel_control){0};
}

/* Open the panel for a matched widget, sharing the click layout. Hover
 * callers pass ephemeral with a centered anchor; clicks pass through the
 * press position. Tray opens only from hover: clicks stay with the tray's
 * own icon handling. */
static void show_version_notes_panel(struct dock *dock);
static bool bar_open_panel(struct dock *dock, struct panel_control panel,
	const struct atom_rect *rect, bool ephemeral, bool middle);

/* A click or keypress inside an ephemeral popup pins it: later mouse-out
 * no longer closes it, and Esc or an outside click does. */
static void popup_pinned(atom_widget *hit, int x, int y, void *data)
{
	(void)hit;
	(void)x;
	(void)y;
	struct dock *dock = data;
	dock->menu_ephemeral = false;
}

/* Any non-Escape keypress with focus pins an ephemeral popup; Escape
 * keeps its dismiss binding. The event always passes through. */
static bool popup_key_filter(atom_widget *window, uint32_t code,
	unsigned mods, const char *keysym, bool pressed, void *data)
{
	(void)window;
	(void)mods;
	(void)keysym;
	struct dock *dock = data;
	if (pressed && dock->menu_ephemeral && code != ATOM_KEY_ESC)
		dock->menu_ephemeral = false;
	return false;
}

static void hover_cancel_close(struct dock *dock)
{
	if (dock->hover_close_timer) {
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_close_timer);
		dock->hover_close_timer = 0;
	}
}

static void hover_arm_close(struct dock *dock)
{
	if (open_menu != dock || !dock->menu_ephemeral)
		return;
	hover_cancel_close(dock);
	dock->hover_close_timer = atom_loop_timer(atom_main_loop(),
		EPHEMERAL_GRACE_MS, hover_close_fire, dock);
	if (!dock->hover_close_timer)
		hover_close_fire(dock);
}

static bool hover_close_fire(void *data)
{
	struct dock *dock = data;
	dock->hover_close_timer = 0;
	if (open_menu == dock && dock->menu_ephemeral &&
	    !dock->popup_inside && dock->hover_anchor == NULL)
		close_menu();
	return false;
}

static void popup_hover(atom_widget *window, bool inside, void *data)
{
	struct dock *dock = data;
	if (dock->menu != window)
		return;
	dock->popup_inside = inside;
	if (inside)
		hover_cancel_close(dock);
	else
		hover_arm_close(dock);
}

static bool hover_open_fire(void *data);

static void bar_widget_hover(atom_widget *window, atom_widget *hover, void *data)
{
	struct dock *dock = data;
	if (dock->window != window)
		return;
	struct panel_control panel = hit_panel_widget(dock, hover);
	atom_widget *owner = panel.widget;
	if (owner == NULL) {
		if (dock->hover_open_timer) {
			atom_loop_timer_cancel(atom_main_loop(),
				dock->hover_open_timer);
			dock->hover_open_timer = 0;
		}
		dock->hover_anchor = NULL;
		dock->hover_panel = PANEL_NONE;
		hover_arm_close(dock);
		return;
	}
	if (open_menu == dock && !dock->menu_ephemeral)
		return;
	if (open_menu == dock && dock->menu_ephemeral) {
		if (dock->hover_panel == panel.kind) {
			hover_cancel_close(dock);
			dock->hover_anchor = owner;
			return;
		}
		close_menu();
	}
	dock->hover_anchor = owner;
	dock->hover_panel = panel.kind;
	hover_cancel_close(dock);
	if (dock->hover_open_timer)
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_open_timer);
	dock->hover_open_timer = atom_loop_timer(atom_main_loop(),
		HOVER_OPEN_MS, hover_open_fire, dock);
	if (!dock->hover_open_timer)
		hover_open_fire(dock);
}

static bool hover_open_fire(void *data)
{
	struct dock *dock = data;
	dock->hover_open_timer = 0;
	if (open_menu != NULL || dock->hover_anchor == NULL)
		return false;
	struct panel_control panel = hit_panel_widget(dock, dock->hover_anchor);
	atom_widget *anchor = panel.widget;
	if (anchor == NULL || anchor != dock->hover_anchor)
		return false;
	/* Center like a click at the widget middle so the panel covers it. */
	struct atom_rect rect = *centered_under(anchor, 0);
	if (!bar_open_panel(dock, panel, &rect, true, false) ||
	    open_menu != dock) {
		dock->hover_anchor = NULL;
		dock->hover_panel = PANEL_NONE;
		return false;
	}
	dock->hover_panel = panel.kind;
	dock->hover_anchor = anchor;
	return false;
}

/* Shared panel opener for clicks and hover. middle selects the clock
 * timezone view; hover always passes false. */
static bool bar_open_panel(struct dock *dock, struct panel_control panel,
	const struct atom_rect *rect, bool ephemeral, bool middle)
{
	switch (panel.kind) {
	case PANEL_GO: {
		struct atom_rect area = atom_geometry(panel.widget);
		int scale = atom_widget_px(panel.widget, 1200);
		int x = scale ? (int)((long)area.x * 1200 / scale) : rect->x;
		struct atom_rect anchor = {x, 0, 1, BAR_HEIGHT};
		if (open_popup(dock, panel.widget, &anchor, ephemeral))
			set_menu_route(dock, "root");
		return true;
	}
	case PANEL_CLOCK:
		if (open_popup(dock, dock->window, centered_under(panel.widget, rect->x),
		    ephemeral))
			show_clock_page(dock, middle);
		return true;
	case PANEL_WEATHER:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_weather(dock);
		return true;
	case PANEL_TIDES:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_tides(dock);
		return true;
	case PANEL_AGENTS:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_agents(dock);
		return true;
	case PANEL_TRAY:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_tray(dock);
		return true;
	case PANEL_SYSINFO:
		if (!middle &&
		    open_popup_sized(dock, dock->window, rect, SYSINFO_WIDTH,
		    ephemeral))
			show_sysinfo(dock);
		return true;
	case PANEL_NETWORK:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_network(dock);
		return true;
	case PANEL_BLUETOOTH:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_bluetooth(dock);
		return true;
	case PANEL_AUDIO:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_audio(dock);
		return true;
	case PANEL_DISPLAY:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_display(dock);
		return true;
	case PANEL_MONITOR:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_monitor(dock);
		return true;
	case PANEL_POWER:
		if (open_popup(dock, dock->window, rect, ephemeral))
			show_power(dock);
		return true;
	case PANEL_KEYBOARD_BOARD:
		if (!middle && open_popup(dock, dock->window, rect, ephemeral))
			show_keyboard_board(dock);
		return true;
	case PANEL_VERSION:
		if (!middle &&
		    open_popup_sized(dock, dock->window, rect,
		    version_notes_width(dock), ephemeral))
			show_version_notes_panel(dock);
		return true;
	case PANEL_NONE:
	case PANEL_KIND_COUNT:
		return false;
	}
	return false;
}

/* Middle/right gestures run before the shared panel pass so a press never
 * opens a panel it was meant to act on. Left (and right where it opened
 * before) falls through to bar_open_panel with the press position. */
static bool bar_press(atom_widget *hit, int x, int y,
	enum atom_pointer_button button, void *data)
{
	(void)y;
	struct dock *dock = data;
	/* A press wins over a pending hover-open: it opens permanent. */
	if (dock->hover_open_timer) {
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_open_timer);
		dock->hover_open_timer = 0;
	}
	dock->hover_anchor = NULL;
	dock->hover_panel = PANEL_NONE;
	struct atom_rect anchor = {x, 0, 1, BAR_HEIGHT};
	struct panel_control panel = hit_panel_widget(dock, hit);
	if (panel.widget)
		hit = panel.widget;
	switch (panel.kind) {
	case PANEL_GO:
		return button == ATOM_POINTER_LEFT &&
			bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_CLOCK:
		if (button == ATOM_POINTER_RIGHT) {
			if (!cycle_clock() && dock->window)
				atom_tooltip_show(hit, "Could not save clock format");
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false,
			button == ATOM_POINTER_MIDDLE);
	case PANEL_WEATHER:
		if (button == ATOM_POINTER_MIDDLE) {
			weather_refresh();
			return true;
		}
		if (button == ATOM_POINTER_RIGHT) {
			weather_notify();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_TIDES:
		if (button == ATOM_POINTER_MIDDLE) {
			tides_refresh();
			return true;
		}
		if (button == ATOM_POINTER_RIGHT) {
			tides_notify();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_AGENTS:
		if (button == ATOM_POINTER_MIDDLE) {
			agents_next();
			return true;
		}
		if (button == ATOM_POINTER_RIGHT) {
			agents_launch(hit);
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_NETWORK:
		if (button == ATOM_POINTER_MIDDLE) {
			network_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_BLUETOOTH:
		if (button == ATOM_POINTER_RIGHT) {
			bluetooth_toggle_power();
			return true;
		}
		if (button == ATOM_POINTER_MIDDLE) {
			bluetooth_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_AUDIO:
		if (button == ATOM_POINTER_RIGHT) {
			audio_toggle_mute();
			return true;
		}
		if (button == ATOM_POINTER_MIDDLE) {
			audio_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_DISPLAY:
		if (button == ATOM_POINTER_RIGHT) {
			display_toggle_nightlight();
			return true;
		}
		if (button == ATOM_POINTER_MIDDLE) {
			display_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_MONITOR:
		if (button == ATOM_POINTER_RIGHT) {
			display_toggle_nightlight();
			return true;
		}
		if (button == ATOM_POINTER_MIDDLE) {
			monitor_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_POWER:
		if (button == ATOM_POINTER_RIGHT) {
			power_toggle_percentage();
			return true;
		}
		if (button == ATOM_POINTER_MIDDLE) {
			power_refresh();
			return true;
		}
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_SYSINFO:
		if (button == ATOM_POINTER_MIDDLE)
			return true;
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_KEYBOARD_BOARD:
		if (button == ATOM_POINTER_MIDDLE)
			return true;
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_VERSION:
		if (button == ATOM_POINTER_MIDDLE)
			return false;
		return bar_open_panel(dock, panel, &anchor, false, false);
	case PANEL_NONE:
	case PANEL_TRAY:
	case PANEL_KIND_COUNT:
		break;
	}
	if (button == ATOM_POINTER_MIDDLE)
		return false;
	if (hit == dock->compact_button || hit == dock->only_button ||
	    prog_overflow_hit(dock, hit)) {
		if (open_popup_sized(dock, hit, &anchor, OVERFLOW_WIDTH, false))
			show_overflow(dock, SIZE_MAX);
		return true;
	}
	if (bar_widgets_recording_idle(hit)) {
		if (member(menu_data, recording_route) &&
		    open_popup(dock, hit, &anchor, false))
			set_menu_route(dock, recording_route);
		return true;
	}
	if (hit != dock->window && hit != dock->shown &&
	    hit != dock->gap_left && hit != dock->gap_right && hit != dock->center &&
	    atom_data_get(hit) != dock)
		return false;
	if (open_popup(dock, dock->window, &anchor, false))
		set_menu_route(dock, "");
	return true;
}

static const char *entry_id(dock_json *entry)
{
	return dock_json_is_type(entry, DOCK_JSON_STRING) ?
		dock_json_get_string(entry) : string(entry, "id");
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
	if (!strcmp(id, KEYBOARD_LAYOUT_ID))
		return keyboard_layout_add(row, false);
	if (!strcmp(id, KEYBOARD_EXPLORER_ID))
		return keyboard_explorer_add(dock, row);
	if (!strcmp(id, "fred.tamversion")) {
		atom_widget *version = version_widget_add(row, show_bar_notes,
			NULL, false);
		return version ? register_panel(dock, version, PANEL_VERSION) : NULL;
	}
	if (strcmp(id, "fred.clock") == 0) {
		atom_widget *clock = atom_button_add(row, clock_label());
		if (clock) {
			atom_style(clock, "flat");
			return register_panel(dock, clock, PANEL_CLOCK);
		}
		return clock;
	}
	if (!strcmp(id, WEATHER_ID)) {
		atom_widget *weather = atom_button_add(row, weather_label());
		if (weather) {
			atom_style(weather, "flat");
			return register_panel(dock, weather, PANEL_WEATHER);
		}
		return weather;
	}
	if (!strcmp(id, TIDES_ID)) {
		atom_widget *tides = atom_button_add(row, tides_label());
		if (tides) {
			atom_style(tides, "flat");
			return register_panel(dock, tides, PANEL_TIDES);
		}
		return tides;
	}
	if (!strcmp(id, AGENTS_ID)) {
		atom_widget *agents = atom_button_add(row, AGENTS_GLYPH);
		if (agents) {
			atom_style(agents, agents_alarming() ? "danger" : "flat");
			atom_visible_set(agents, agents_visible());
			return register_panel(dock, agents, PANEL_AGENTS);
		}
		return agents;
	}
	if (!strcmp(id, SYSINFO_ID)) {
		atom_widget *sysinfo = atom_button_add(row, SYSINFO_GLYPH);
		if (sysinfo) {
			atom_style(sysinfo, "flat");
			return register_panel(dock, sysinfo, PANEL_SYSINFO);
		}
		return sysinfo;
	}
	if (!strcmp(id, NETWORK_ID)) {
		atom_widget *network = atom_button_add(row, network_label());
		if (network) {
			atom_style(network, "flat");
			return register_panel(dock, network, PANEL_NETWORK);
		}
		return network;
	}
	if (!strcmp(id, BLUETOOTH_ID)) {
		atom_widget *bluetooth = atom_button_add(row, bluetooth_label());
		if (bluetooth) {
			atom_style(bluetooth, "flat");
			atom_visible_set(bluetooth, bluetooth_visible());
			return register_panel(dock, bluetooth, PANEL_BLUETOOTH);
		}
		return bluetooth;
	}
	if (!strcmp(id, AUDIO_ID)) {
		atom_widget *audio = atom_button_add(row, audio_label());
		if (audio) {
			atom_style(audio, "flat");
			return register_panel(dock, audio, PANEL_AUDIO);
		}
		return audio;
	}
	if (!strcmp(id, DISPLAY_ID)) {
		atom_widget *display = atom_button_add(row, display_label());
		if (display) {
			atom_style(display, "flat");
			return register_panel(dock, display, PANEL_DISPLAY);
		}
		return display;
	}
	if (!strcmp(id, MONITOR_ID)) {
		atom_widget *mon = atom_button_add(row, monitor_label());
		if (mon) {
			atom_style(mon, "flat");
			return register_panel(dock, mon, PANEL_MONITOR);
		}
		return mon;
	}
	if (!strcmp(id, POWER_ID)) {
		atom_widget *power = atom_button_add(row, power_label());
		if (power) {
			atom_style(power, "flat");
			atom_visible_set(power, power_visible());
			return register_panel(dock, power, PANEL_POWER);
		}
		return power;
	}
	if (!strcmp(id, TRAY_ID)) {
		struct tray_actions actions = {
			.dock = dock,
			.popup = tray_open_popup,
			.show_panel = tray_ui_show,
			.show_menu = tray_ui_menu,
		};
		atom_widget *tray = tray_bar_add(row, &actions);
		if (tray) {
			atom_visible_set(tray, tray_visible());
			return register_panel(dock, tray, PANEL_TRAY);
		}
		return tray;
	}
	if (bar_widgets_supported(id)) {
		atom_widget *group = bar_widgets_add(row, id, dock->output.name,
			&dock->revealed, &dock->frozen, show_recording, dock);
		if (group)
			atom_data_set(group, dock);
		return group;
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
	dock_json *sections = member(layout, "layout");
	dock_json *entries = member(sections, groups[group]);
	if (!sections && group == 1) {
		atom_widget *clock = add_control(dock, row, "fred.clock");
		if (clock) {
			dock->anchor_index = dock->control_count;
			dock->controls[dock->control_count] = "fred.clock";
			dock->control_widgets[dock->control_count] = clock;
			dock->control_displaced[dock->control_count] = false;
			dock->control_count++;
		}
		return clock;
	}
	if (!dock_json_is_type(entries, DOCK_JSON_ARRAY))
		return NULL;
	atom_widget *configured = NULL, *clock = NULL;
	size_t configured_index = SIZE_MAX, clock_index = SIZE_MAX;
	const char *wanted = string(layout, "centerAnchor");
	size_t n = dock_json_array_length(entries);
	for (size_t i = 0; i < n && i < GROUP_LIMIT; i++) {
		const char *id = entry_id(dock_json_array_get_idx(entries, i));
		atom_widget *control = add_control(dock, row, id);
		if (!control)
			continue;
		size_t index = dock->control_count;
		dock->controls[index] = id;
		dock->control_widgets[index] = control;
		dock->control_displaced[index] = false;
		dock->control_count++;
		if (!configured && strcmp(id, wanted) == 0 && strcmp(id, "tamlinux.indicators") != 0) {
			configured = control;
			configured_index = index;
		}
		if (!clock && strcmp(id, "fred.clock") == 0) {
			clock = control;
			clock_index = index;
		}
	}
	if (group == 1) {
		dock->clock_anchor = clock;
		dock->anchor_index = configured ? configured_index : clock_index;
	}
	return configured ? configured : clock;
}

static dock_json *clock_entry(void)
{
	return member(member(settings, "entries"), "fred.clock");
}

static bool clock_enabled(void)
{
	if (hidden)
		return false;
	dock_json *sections = member(layout, "layout");
	if (!sections)
		return true;
	for (size_t i = 0; i < G_N_ELEMENTS(groups); i++) {
		dock_json *entries = member(sections, groups[i]);
		if (!dock_json_is_type(entries, DOCK_JSON_ARRAY))
			continue;
		size_t count = MIN(dock_json_array_length(entries), GROUP_LIMIT);
		for (size_t j = 0; j < count; j++)
			if (!strcmp(entry_id(dock_json_array_get_idx(entries, j)), "fred.clock"))
				return true;
	}
	return false;
}

static void update_clock(void)
{
	if (!clock_update(clock_entry(), clock_enabled()))
		return;
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_CLOCK)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			atom_button_text_set(widget, clock_label());
		}
	}
}

static void weather_changed(void)
{
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_WEATHER)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			atom_button_text_set(widget, weather_label());
		}
	}
}

static void tides_changed(void)
{
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_TIDES)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			atom_button_text_set(widget, tides_label());
		}
	}
}

static bool control_is_displaced(struct dock *dock, atom_widget *widget)
{
	for (size_t i = 0; i < dock->control_count; i++) {
		if (dock->control_widgets[i] == widget)
			return dock->control_displaced[i];
	}
	return false;
}

static void agents_changed(void)
{
	bool vis = agents_visible();
	bool alarm = agents_alarming();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_AGENTS)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = vis && !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_style(widget, alarm ? "danger" : "flat");
		}
	}
}

static void sysinfo_changed(void)
{
	(void)docks;
}

static void network_changed(void)
{
	const char *label = network_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_NETWORK)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			atom_button_text_set(widget, label);
		}
	}
}

static void bluetooth_changed(void)
{
	bool vis = bluetooth_visible();
	const char *label = bluetooth_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_BLUETOOTH)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = vis && !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_button_text_set(widget, label);
		}
	}
}

static void audio_changed(void)
{
	const char *label = audio_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_AUDIO)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_button_text_set(widget, label);
		}
	}
}

static void monitor_changed(void)
{
	const char *label = monitor_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_MONITOR)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_button_text_set(widget, label);
		}
	}
}

static void display_changed(void)
{
	const char *label = display_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_DISPLAY)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_button_text_set(widget, label);
		}
	}
}

static void tray_changed(void)
{
	bool vis = tray_visible();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_TRAY)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = vis && !control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			tray_bar_sync(widget);
		}
	}
}

static void power_changed(void)
{
	const char *label = power_label();
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		struct dock *dock = &docks[i];
		for (size_t j = 0; j < dock->panel_count; j++) {
			if (dock->panels[j].kind != PANEL_POWER)
				continue;
			atom_widget *widget = dock->panels[j].widget;
			bool show = power_visible() &&
				!control_is_displaced(dock, widget);
			atom_visible_set(widget, show);
			atom_button_text_set(widget, label);
		}
	}
}

/* Persist the power percentage toggle, mirroring tray_request_save so
 * another widget's concurrent edit is retained. */
bool power_request_save(void)
{
	if (!settings_path)
		return false;
	/* Read the current document again so another widget's edit is retained. */
	struct stat stamp = {0};
	dock_json *latest = load_object(settings_path, &stamp);
	dock_json *version = member(latest, "version");
	dock_json *entries = member(latest, "entries");
	bool valid = dock_json_is_type(version, DOCK_JSON_INT) &&
		dock_json_get_int(version) == 1 && dock_json_is_type(entries, DOCK_JSON_OBJECT);
	struct stat current;
	bool absent = !latest && lstat(settings_path, &current) < 0 && errno == ENOENT;
	bool unchanged = valid && stat(settings_path, &current) == 0 && same_file(&stamp, &current);
	bool saved = false;
	if (absent || unchanged) {
		if (absent) {
			g_autofree char *dir = g_path_get_dirname(settings_path);
			absent = tam_fs_mkdir_p(dir, 0700);
		}
		if (absent || unchanged) {
			dock_json *values = power_settings_values();
			saved = power_save_settings(settings_path, latest, values);
			dock_json_put(values);
		}
	}
	dock_json_put(latest);
	if (saved)
		refresh_settings();
	return saved;
}

/* Persist tray pin/hide changes, mirroring save_clock_settings so another
 * widget's concurrent edit is retained. */
bool tray_request_save(void)
{
	if (!settings_path)
		return false;
	/* Read the current document again so another widget's edit is retained. */
	struct stat stamp = {0};
	dock_json *latest = load_object(settings_path, &stamp);
	dock_json *version = member(latest, "version");
	dock_json *entries = member(latest, "entries");
	bool valid = dock_json_is_type(version, DOCK_JSON_INT) &&
		dock_json_get_int(version) == 1 && dock_json_is_type(entries, DOCK_JSON_OBJECT);
	struct stat current;
	bool absent = !latest && lstat(settings_path, &current) < 0 && errno == ENOENT;
	bool unchanged = valid && stat(settings_path, &current) == 0 && same_file(&stamp, &current);
	bool saved = false;
	if (absent || unchanged) {
		if (absent) {
			g_autofree char *dir = g_path_get_dirname(settings_path);
			absent = tam_fs_mkdir_p(dir, 0700);
		}
		if (absent || unchanged) {
			dock_json *values = tray_settings_values();
			saved = tray_save_settings(settings_path, latest, values);
			dock_json_put(values);
		}
	}
	dock_json_put(latest);
	if (saved)
		refresh_settings();
	return saved;
}

static void dock_closed(atom_widget *widget, void *data)
{
	struct dock *dock = data;
	if (open_menu == dock)
		close_menu();
	if (dock->hover_timer)
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_timer);
	dock->hover_timer = 0;
	if (dock->hover_open_timer)
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_open_timer);
	dock->hover_open_timer = 0;
	if (dock->hover_close_timer)
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_close_timer);
	dock->hover_close_timer = 0;
	dock->menu_ephemeral = false;
	dock->popup_inside = false;
	dock->hover_anchor = NULL;
	dock->hover_panel = PANEL_NONE;
	dock->revealed = false;
	dock->panel_count = 0;
	dock->control_count = 0;
	dock->window = NULL;
	atom_del(widget);
}

static atom_widget *add_go(struct dock *dock, atom_widget *row)
{
	atom_widget *go = atom_button_add(row, "Go");
	if (go)
		atom_style(go, "flat");
	return go ? register_panel(dock, go, PANEL_GO) : NULL;
}

/* The bar window has no padding, so its rows fill the bar's height and
 * the controls center vertically. A small end piece keeps the old inset
 * from the screen edges; with the row spacing it makes 10 pixels. */
static atom_widget *edge_add(struct dock *dock, atom_widget *row)
{
	atom_widget *edge = atom_box_add(row, ATOM_HORIZONTAL);
	if (edge) {
		atom_box_padding_set(edge, 0);
		atom_min_size(edge, 2, 0);
		atom_data_set(edge, dock);
	}
	return edge;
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
	dock_json *sections = member(layout, "layout");
	if (!sections)
		return true;
	dock_json *entries = member(sections, "center");
	if (!dock_json_is_type(entries, DOCK_JSON_ARRAY))
		return false;
	const char *wanted = string(layout, "centerAnchor");
	for (size_t i = 0; i < dock_json_array_length(entries) && i < GROUP_LIMIT; i++) {
		const char *id = entry_id(dock_json_array_get_idx(entries, i));
		if (strcmp(id, "fred.clock") == 0)
			return true;
		if (strcmp(id, wanted) == 0) {
			if (!strcmp(id, "fred.workspaces") || !strcmp(id, "fred.tamversion") ||
			    !strcmp(id, WEATHER_ID) || !strcmp(id, TIDES_ID) ||
			    !strcmp(id, AGENTS_ID) || !strcmp(id, SYSINFO_ID) ||
			    !strcmp(id, NETWORK_ID) || !strcmp(id, BLUETOOTH_ID) ||
			    !strcmp(id, AUDIO_ID) || !strcmp(id, DISPLAY_ID) ||
			    !strcmp(id, TRAY_ID) || !strcmp(id, POWER_ID) ||
			    !strcmp(id, KEYBOARD_LAYOUT_ID) || !strcmp(id, KEYBOARD_EXPLORER_ID))
				return true;
			GDesktopAppInfo *app = pin_info(id);
			if (app) {
				g_object_unref(app);
				return true;
			}
		}
	}
	return false;
}

/* Test hook: with TAMLINUX_DOCK_ROW_LOG set, record each bar row switch
 * as "output width name" for the headless progressive-rows proof. */
static void log_bar_row(struct dock *dock, int width, atom_widget *row)
{
	const char *path = getenv("TAMLINUX_DOCK_ROW_LOG");
	if (!path || !*path)
		return;
	const char *name = "full";
	if (row == dock->overflow_only)
		name = "only";
	else if (row == dock->compact)
		name = "compact";
	else {
		for (size_t l = 0; l < PROG_LEVELS; l++) {
			if (row == dock->prog[l]) {
				static char prog_name[32];
				snprintf(prog_name, sizeof(prog_name), "prog%zu",
					prog_keeps[l]);
				name = prog_name;
				break;
			}
		}
	}
	FILE *log = fopen(path, "a");
	if (!log)
		return;
	fprintf(log, "%s %d %s\n", dock->output.name, width, name);
	fclose(log);
}

static void prepare_bar(atom_widget *window, int width, void *data)
{
	(void)window;
	struct dock *dock = data;
	bool keyboard_anchor = dock->anchor_index != SIZE_MAX &&
		!strcmp(dock->controls[dock->anchor_index], KEYBOARD_LAYOUT_ID);
	bool agents_anchor = dock->anchor_index != SIZE_MAX &&
		!strcmp(dock->controls[dock->anchor_index], AGENTS_ID);
	bool bluetooth_anchor = dock->anchor_index != SIZE_MAX &&
		!strcmp(dock->controls[dock->anchor_index], BLUETOOTH_ID);
	bool dynamic_anchor = keyboard_anchor || agents_anchor || bluetooth_anchor;
	bool anchor_hidden = (keyboard_anchor && !keyboard_layout_visible()) ||
		(agents_anchor && !agents_visible()) ||
		(bluetooth_anchor && !bluetooth_visible());
	if (dynamic_anchor && dock->keyboard_anchor_visible == anchor_hidden) {
		dock->keyboard_anchor_visible = !anchor_hidden;
		atom_widget *anchor = anchor_hidden ? dock->clock_anchor : dock->bar_anchor;
		dock->centered = anchor != NULL;
		atom_box_center_on(dock->row, anchor, dock->gap_left, dock->gap_right);
	}

	/* Hover can reveal indicators in spare space, but it must not replace
	 * the row under the pointer with a narrower Overflow row. */
	if (dock->revealed && !dock->frozen &&
	    !atom_box_fits(dock->shown, width, dock->shown == dock->row && dock->centered)) {
		dock->revealed = false;
		bar_widgets_update();
	}

	atom_widget *row = dock->row;
	if (dock->control_count && !atom_box_fits(row, width, dock->centered)) {
		row = NULL;
		for (size_t l = 0; l < PROG_LEVELS; l++) {
			if (dock->prog[l] && atom_box_fits(dock->prog[l], width, false)) {
				row = dock->prog[l];
				break;
			}
		}
		if (!row) {
			row = dock->overflow_only;
			if (!anchor_hidden && dock->compact &&
			    atom_box_fits(dock->compact, width, false))
				row = dock->compact;
		}
	}
	log_bar_row(dock, width, row);
	if (row == dock->shown)
		return;
	if (open_menu == dock)
		close_menu();
	atom_visible_set(dock->shown, false);
	atom_visible_set(row, true);
	dock->shown = row;
}

static atom_widget *add_overflow_row(struct dock *dock, const char *anchor_id,
	atom_widget **button)
{
	atom_widget *row = atom_box_add(dock->window, ATOM_HORIZONTAL);
	if (!row)
		return NULL;
	atom_box_spacing_set(row, 8);
	atom_visible_set(row, false);
	size_t panel_count = dock->panel_count;
	atom_widget *left = edge_add(dock, row) && add_go(dock, row) ?
		gap_add(row) : NULL;
	atom_data_set(left, dock);
	if (!left)
		goto failed;
	if (anchor_id) {
		atom_widget *anchor = add_control(dock, row, anchor_id);
		atom_widget *right = gap_add(row);
		if (!anchor || !right)
			goto failed;
		atom_data_set(right, dock);
		atom_box_center_on(row, anchor, left, right);
	}
	*button = atom_button_add(row, "Overflow");
	if (*button && edge_add(dock, row))
		return row;
failed:
	*button = NULL;
	dock->panel_count = panel_count;
	atom_del(row);
	return NULL;
}

/* A progressive row keeps the anchor plus keep trailing controls in layout
 * order, with the Overflow button flush right behind an expanding gap so
 * the bar-end seat click lands exactly like the compact row. Returns NULL
 * when every control is kept: the full bar already covers that width. */
static atom_widget *add_prog_row(struct dock *dock, size_t keep, bool *kept,
	atom_widget **button)
{
	for (size_t l = 0; l < CONTROL_LIMIT; l++)
		kept[l] = false;
	if (!dock->control_count)
		return NULL;
	prog_keep(dock->control_count, dock->anchor_index, keep, kept);
	size_t want = 0;
	for (size_t i = 0; i < dock->control_count; i++)
		want += kept[i] ? 1 : 0;
	if (want >= dock->control_count)
		return NULL;
	atom_widget *row = atom_box_add(dock->window, ATOM_HORIZONTAL);
	if (!row)
		return NULL;
	atom_box_spacing_set(row, 8);
	atom_visible_set(row, false);
	size_t panel_count = dock->panel_count;
	atom_widget *left = edge_add(dock, row) && add_go(dock, row) ?
		gap_add(row) : NULL;
	atom_data_set(left, dock);
	if (!left)
		goto failed;
	atom_widget *anchor = NULL;
	for (size_t i = 0; i < dock->control_count; i++) {
		if (!kept[i])
			continue;
		atom_widget *control = add_control(dock, row, dock->controls[i]);
		if (!control) {
			kept[i] = false;
			continue;
		}
		if (i == dock->anchor_index)
			anchor = control;
	}
	atom_widget *right = gap_add(row);
	if (!right)
		goto failed;
	atom_data_set(right, dock);
	if (anchor)
		atom_box_center_on(row, anchor, left, right);
	*button = atom_button_add(row, "Overflow");
	if (*button && edge_add(dock, row))
		return row;
failed:
	*button = NULL;
	dock->panel_count = panel_count;
	atom_del(row);
	return NULL;
}

static bool hide_indicators(void *data)
{
	struct dock *dock = data;
	dock->hover_timer = 0;
	dock->revealed = false;
	bar_widgets_update();
	return false;
}

static void bar_hover(atom_widget *window, bool inside, void *data)
{
	(void)window;
	struct dock *dock = data;
	if (dock->hover_timer)
		atom_loop_timer_cancel(atom_main_loop(), dock->hover_timer);
	dock->hover_timer = 0;
	if (inside) {
		dock->revealed = true;
		bar_widgets_update();
		bar_widgets_refresh(true);
	} else {
		dock->hover_timer = atom_loop_timer(atom_main_loop(), 120, hide_indicators, dock);
		if (!dock->hover_timer)
			hide_indicators(dock);
	}
}

static bool add_dock(struct dock *dock)
{
	unsigned edge = bottom ? ATOM_ANCHOR_BOTTOM : ATOM_ANCHOR_TOP;
	dock->window = atom_layer_add("org.tamlinux.dock", dock->output.id,
		ATOM_LAYER_TOP, edge, 0, BAR_HEIGHT);
	if (!dock->window)
		return false;
	atom_layer_exclusive_zone_set(dock->window, exclusive ? BAR_HEIGHT : 0);
	atom_style(dock->window, "dock-bar");
	atom_on(dock->window, ATOM_CLOSE, dock_closed, dock);
	atom_win_button_press_set(dock->window, bar_press, dock);
	atom_win_hover_set(dock->window, bar_hover, dock);
	atom_win_widget_hover_set(dock->window, bar_widget_hover, dock);
	dock->anchor_index = SIZE_MAX;
	dock->compact = dock->compact_button = dock->only_button = NULL;
	for (size_t l = 0; l < PROG_LEVELS; l++)
		dock->prog[l] = dock->prog_buttons[l] = NULL;
	dock->overflow_count = 0;
	dock->row = atom_box_add(dock->window, ATOM_HORIZONTAL);
	if (!dock->row) {
		dock_closed(dock->window, dock);
		return false;
	}
	atom_box_spacing_set(dock->row, 8);
	edge_add(dock, dock->row);
	add_go(dock, dock->row);
	add_group(dock, dock->row, 0);
	dock->gap_left = gap_add(dock->row);
	dock->center = dock->clock_anchor = NULL;
	atom_widget *anchor;
	if (has_center_anchor()) {
		anchor = add_group(dock, dock->row, 1);
	} else {
		dock->center = atom_box_add(dock->row, ATOM_HORIZONTAL);
		atom_box_padding_set(dock->center, 0);
		atom_box_spacing_set(dock->center, 8);
		size_t before_center = dock->control_count;
		if (dock->center)
			add_group(dock, dock->center, 1);
		anchor = dock->control_count != before_center ? dock->center : NULL;
	}
	dock->gap_right = gap_add(dock->row);
	add_group(dock, dock->row, 2);
	edge_add(dock, dock->row);
	dock->bar_anchor = anchor;
	dock->keyboard_anchor_visible = true;
	dock->centered = anchor != NULL;
	atom_box_center_on(dock->row, anchor, dock->gap_left, dock->gap_right);
	dock->shown = dock->row;
	if (!dock->control_count)
		return true;
	dock->overflow_only = add_overflow_row(dock, NULL, &dock->only_button);
	if (dock->anchor_index != SIZE_MAX)
		dock->compact = add_overflow_row(dock, dock->controls[dock->anchor_index],
			&dock->compact_button);
	for (size_t l = 0; l < PROG_LEVELS; l++)
		dock->prog[l] = add_prog_row(dock, prog_keeps[l], dock->prog_kept[l],
			&dock->prog_buttons[l]);
	if (dock->overflow_only)
		atom_win_prepare_layout_set(dock->window, prepare_bar, dock);
	return true;
}

static bool valid_layout(dock_json *doc)
{
	if (!doc)
		return false;
	dock_json *sections = NULL, *position = NULL, *anchor = NULL;
	bool has_sections = dock_json_object_get_ex(doc, "layout", &sections);
	bool has_position = dock_json_object_get_ex(doc, "position", &position);
	if (!(has_sections || has_position) ||
	    (has_sections && !dock_json_is_type(sections, DOCK_JSON_OBJECT)) ||
	    (has_position && position && !dock_json_is_type(position, DOCK_JSON_STRING)) ||
	    (dock_json_object_get_ex(doc, "centerAnchor", &anchor) &&
	     !dock_json_is_type(anchor, DOCK_JSON_STRING)))
		return false;
	for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
		dock_json *entries = NULL;
		if (dock_json_object_get_ex(sections, groups[i], &entries) &&
		    !dock_json_is_type(entries, DOCK_JSON_ARRAY))
			return false;
	}
	return true;
}

static void refresh_settings(void)
{
	dock_json *next = settings_path ? load_object(settings_path, &settings_stamp) : NULL;
	dock_json *version = member(next, "version");
	dock_json *entries = member(next, "entries");
	if (dock_json_is_type(version, DOCK_JSON_INT) && dock_json_get_int(version) == 1 &&
	    dock_json_is_type(entries, DOCK_JSON_OBJECT) && !dock_json_equal(settings, next)) {
		dock_json *indicator = member(entries, "tamlinux.indicators");
		dock_json *version_widget = member(entries, "fred.tamversion");
		dock_json *previous = member(settings, "entries");
		bool indicators_changed = !dock_json_equal(indicator,
			member(previous, "tamlinux.indicators"));
		bool version_changed = !dock_json_equal(version_widget,
			member(previous, "fred.tamversion"));
		if (indicators_changed || version_changed) {
			for (size_t i = 0; i < MAX_OUTPUTS; i++)
				if (docks[i].window)
					dock_closed(docks[i].window, &docks[i]);
			if (indicators_changed)
				bar_widgets_settings(indicator);
			if (version_changed)
				version_widget_settings(version_widget);
		}
		dock_json_put(settings);
		settings = next;
	} else {
		dock_json_put(next);
	}
}

static void refresh_layout(void)
{
	dock_json *next = layout_path ? load_object(layout_path, &layout_stamp) : NULL;
	if (valid_layout(next) && !dock_json_equal(next, layout)) {
		desktop_surface_closed(NULL, NULL);
		for (size_t i = 0; i < MAX_OUTPUTS; i++)
			if (docks[i].window)
				dock_closed(docks[i].window, &docks[i]);
		dock_json_put(layout);
		layout = next;
	} else {
		dock_json_put(next);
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
	refresh_settings();
	refresh_catalog();
	update_clock();
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count = atom_outputs(outputs, MAX_OUTPUTS);
	if (open_menu == &desktop_menu) {
		bool changed = count != desktop_go.count ||
			(find_dock(desktop_menu.output.name) != NULL && hidden);
		for (size_t i = 0; !changed && i < count; i++) {
			const struct atom_output_info *prev = &desktop_go.outputs[i];
			changed = prev->id != outputs[i].id || prev->width != outputs[i].width ||
				prev->height != outputs[i].height || prev->scale != outputs[i].scale;
		}
		if (changed)
			close_menu();
	}
	if (hidden)
		count = 0;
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
			    (docks[i].menu_output.width != outputs[found].width ||
			     docks[i].menu_output.height != outputs[found].height ||
			     docks[i].menu_output.scale != outputs[found].scale))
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
	bar_widgets_update();
	bar_widgets_refresh(false);
	keyboard_layout_update();
	version_widget_refresh();
	bool present[PANEL_KIND_COUNT] = {0};
	for (size_t i = 0; i < MAX_OUTPUTS; i++)
		for (size_t j = 0; j < docks[i].panel_count; j++)
			present[docks[i].panels[j].kind] = true;

	dock_json *entries = member(settings, "entries");
	weather_update(member(entries, WEATHER_ID), present[PANEL_WEATHER]);
	tides_update(member(entries, TIDES_ID), present[PANEL_TIDES]);
	agents_update(member(entries, AGENTS_ID), present[PANEL_AGENTS]);
	sysinfo_update(member(entries, SYSINFO_ID), present[PANEL_SYSINFO]);
	network_update(member(entries, NETWORK_ID), present[PANEL_NETWORK]);
	bluetooth_update(member(entries, BLUETOOTH_ID), present[PANEL_BLUETOOTH]);
	audio_update(member(entries, AUDIO_ID), present[PANEL_AUDIO]);
	display_update(member(entries, DISPLAY_ID), present[PANEL_DISPLAY]);
	monitor_update(member(entries, MONITOR_ID), present[PANEL_MONITOR]);
	tray_update(member(entries, TRAY_ID), layout, present[PANEL_TRAY]);
	power_update(member(entries, POWER_ID), present[PANEL_POWER]);
	return true;
}

static const char *canonical_panel_id(const char *id)
{
	if (!id || !*id)
		return NULL;
	if (strcmp(id, "fred.monitor") == 0)
		return DISPLAY_ID;
	if (strcmp(id, "fred.clock") == 0 ||
	    strcmp(id, WEATHER_ID) == 0 ||
	    strcmp(id, TIDES_ID) == 0 ||
	    strcmp(id, AGENTS_ID) == 0 ||
	    strcmp(id, SYSINFO_ID) == 0 ||
	    strcmp(id, "fred.tamversion") == 0 ||
	    strcmp(id, NETWORK_ID) == 0 ||
	    strcmp(id, BLUETOOTH_ID) == 0 ||
	    strcmp(id, AUDIO_ID) == 0 ||
	    strcmp(id, DISPLAY_ID) == 0 ||
	    strcmp(id, TRAY_ID) == 0 ||
	    strcmp(id, POWER_ID) == 0 ||
	    strcmp(id, DISK_SPEEDTEST_ID) == 0 ||
	    strcmp(id, CLIPBOARD_PANEL_ID) == 0)
		return id;
	return NULL;
}

static bool is_bar_panel_id(const char *id)
{
	if (!id)
		return false;
	if (strcmp(id, "fred.monitor") == 0)
		id = DISPLAY_ID;
	if (strcmp(id, POWER_ID) == 0)
		return power_visible();
	if (strcmp(id, DISPLAY_ID) == 0)
		return display_visible();
	return strcmp(id, "fred.clock") == 0 ||
		strcmp(id, WEATHER_ID) == 0 ||
		strcmp(id, TIDES_ID) == 0 ||
		strcmp(id, AGENTS_ID) == 0 ||
		strcmp(id, SYSINFO_ID) == 0 ||
		strcmp(id, "fred.tamversion") == 0 ||
		strcmp(id, NETWORK_ID) == 0 ||
		strcmp(id, BLUETOOTH_ID) == 0 ||
		strcmp(id, AUDIO_ID) == 0;
}

static void show_version_notes_panel(struct dock *dock)
{
	atom_widget *col = replace_popup_body(dock);
	if (col)
		atom_expand(col, 1, 1);
	if (!col || !version_notes_panel(col)) {
		close_menu();
		return;
	}
	fit_popup(dock, version_notes_width(dock));
}

static bool open_panel_by_id(const char *focused, const char *raw_id)
{
	const char *id = canonical_panel_id(raw_id);
	if (!id)
		return false;
	struct dock *dock = find_dock(focused);
	if (!dock)
		return false;

	bool is_disk = strcmp(id, DISK_SPEEDTEST_ID) == 0;
	bool is_clipboard = strcmp(id, CLIPBOARD_PANEL_ID) == 0;
	char target_win[64] = "";
	char target_app[128] = "";
	if (is_clipboard)
		dock_compositor_focused_window(target_win, sizeof(target_win),
			target_app, sizeof(target_app));

	close_menu();
	if (!open_overlay(dock))
		return false;
	atom_widget *card = atom_box_add(dock->menu, ATOM_VERTICAL);
	if (!card) {
		close_menu();
		return false;
	}
	atom_style(card, "card");
	atom_box_padding_set(card, 0);
	bool is_sysinfo = strcmp(id, SYSINFO_ID) == 0;
	bool is_version = strcmp(id, "fred.tamversion") == 0;
	int avail_h = 500;
	if (dock->output.height > 0) {
		int sc = dock->output.scale > 0 ? dock->output.scale : 1;
		avail_h = MAX(200, dock->output.height / sc - BAR_HEIGHT - 24);
	}
	int card_w = is_disk ? 320 :
		(is_clipboard ? 640 :
		(is_sysinfo ? SYSINFO_WIDTH :
		(is_version ? version_notes_width(dock) : MENU_WIDTH)));
	int card_h = is_disk ? 0 :
		(is_clipboard ? MIN(520, avail_h) :
		(is_sysinfo ? avail_h : 500));
	atom_min_size(card, card_w, card_h);
	if (!is_disk)
		atom_expand(card, 1, 1);
	atom_align(card, ATOM_CENTER,
		(is_disk || is_clipboard) ? ATOM_CENTER : (bottom ? ATOM_END : ATOM_START));
	dock->menu_parent = card;

	if (is_disk) {
		if (!disk_speedtest_panel(card, close_menu)) {
			close_menu();
			return false;
		}
		g_strlcpy(open_panel_id, id, sizeof(open_panel_id));
		return open_menu == dock;
	}
	if (is_clipboard) {
		if (!clipboard_panel_show(card, dock->menu, close_menu, target_win, target_app)) {
			close_menu();
			return false;
		}
		g_strlcpy(open_panel_id, id, sizeof(open_panel_id));
		return open_menu == dock;
	}

	if (strcmp(id, "fred.clock") == 0)
		show_clock_page(dock, false);
	else if (strcmp(id, WEATHER_ID) == 0)
		show_weather(dock);
	else if (strcmp(id, TIDES_ID) == 0)
		show_tides(dock);
	else if (strcmp(id, AGENTS_ID) == 0)
		show_agents(dock);
	else if (strcmp(id, SYSINFO_ID) == 0)
		show_sysinfo(dock);
	else if (strcmp(id, "fred.tamversion") == 0)
		show_version_notes_panel(dock);
	else if (strcmp(id, NETWORK_ID) == 0)
		show_network(dock);
	else if (strcmp(id, BLUETOOTH_ID) == 0)
		show_bluetooth(dock);
	else if (strcmp(id, AUDIO_ID) == 0)
		show_audio(dock);
	else if (strcmp(id, DISPLAY_ID) == 0)
		show_display(dock);
	else if (strcmp(id, TRAY_ID) == 0)
		show_tray(dock);
	else if (strcmp(id, POWER_ID) == 0)
		show_power(dock);

	if (open_menu != dock)
		return false;
	g_strlcpy(open_panel_id, id, sizeof(open_panel_id));
	return true;
}

static bool save_layout_field(const char *position_val, int transparent_val)
{
	if (!layout_path)
		return false;
	struct stat stamp = {0};
	dock_json *doc = load_object(layout_path, &stamp);
	if (!valid_layout(doc)) {
		dock_json_put(doc);
		if (!layout)
			return false;
		const char *serialized = dock_json_format(layout, DOCK_JSON_COMPACT);
		doc = serialized ? dock_json_parse_strict(serialized, strlen(serialized),
			DOCK_JSON_OBJECT) : NULL;
		if (!doc)
			return false;
	}
	if (position_val)
		dock_json_object_add(doc, "position", dock_json_new_string(position_val));
	if (transparent_val >= 0)
		dock_json_object_add(doc, "transparent",
			dock_json_new_boolean(transparent_val != 0));
	const char *json = dock_json_format(doc, DOCK_JSON_PRETTY_SPACED);
	g_autofree char *bytes = json ? g_strdup_printf("%s\n", json) : NULL;
	bool ok = false;
	if (bytes) {
		g_autofree char *dir = g_path_get_dirname(layout_path);
		if (tam_fs_mkdir_p(dir, 0700))
			ok = tam_fs_write_atomic(layout_path, bytes, strlen(bytes),
				TAM_FS_KEEP_MODE, 0600) >= 0;
	}
	dock_json_put(doc);
	if (ok) {
		memset(&layout_stamp, 0, sizeof(layout_stamp));
		refresh_outputs(NULL);
	}
	return ok;
}

static bool write_bar_flag(bool hide)
{
	if (hidden_path) {
		if (hide) {
			g_autofree char *dir = g_path_get_dirname(hidden_path);
			if (!tam_fs_mkdir_p(dir, 0700))
				return false;
			if (tam_fs_write_atomic(hidden_path, "", 0, 0, 0600) < 0)
				return false;
		} else if (unlink(hidden_path) < 0 && errno != ENOENT) {
			return false;
		}
	}
	hidden = hide;
	refresh_outputs(NULL);
	return true;
}

static bool handle_shell_cmd(const char *focused, int argc,
	const char *const *argv, char *reply, size_t reply_size)
{
	if (argc < 1 || !argv[0])
		return false;
	const char *method = argv[0];

	if (strcmp(method, "toggleBar") == 0 || strcmp(method, "setBar") == 0) {
		const char *mode = strcmp(method, "toggleBar") == 0 ? "toggle" :
			(argc >= 2 ? argv[1] : "");
		bool next = hidden;
		if (strcmp(mode, "toggle") == 0)
			next = !hidden;
		else if (strcmp(mode, "off") == 0)
			next = true;
		else if (strcmp(mode, "on") == 0)
			next = false;
		else {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		if (!write_bar_flag(next))
			return false;
		g_strlcpy(reply, hidden ? "hidden" : "shown", reply_size);
		return true;
	}

	if (strcmp(method, "setBarPosition") == 0) {
		if (argc != 2 || (strcmp(argv[1], "top") != 0 && strcmp(argv[1], "bottom") != 0)) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		edge_override = NULL;
		save_layout_field(argv[1], -1);
		bottom = strcmp(argv[1], "bottom") == 0;
		g_strlcpy(reply, argv[1], reply_size);
		return true;
	}

	if (strcmp(method, "toggleBarTransparency") == 0) {
		dock_json *cur = member(layout, "transparent");
		bool next = !(dock_json_is_type(cur, DOCK_JSON_BOOL) &&
			dock_json_get_boolean(cur));
		save_layout_field(NULL, next ? 1 : 0);
		g_strlcpy(reply, next ? "transparent" : "opaque", reply_size);
		return true;
	}

	if (strcmp(method, "refreshIndicators") == 0) {
		bar_widgets_refresh(true);
		size_t live = 0;
		for (size_t i = 0; i < MAX_OUTPUTS; i++)
			if (docks[i].window)
				live++;
		snprintf(reply, reply_size, "%zu", live);
		return true;
	}

	if (strcmp(method, "clipboardClear") == 0) {
		struct clipboard_store *store = clipboard_history_store();
		clipboard_store_clear(store);
		clipboard_store_save(store);
		clipboard_panel_refresh();
		g_strlcpy(reply, "ok", reply_size);
		return true;
	}

	if (strcmp(method, "clipboardStatus") == 0) {
		size_t count = clipboard_store_count(clipboard_history_store());
		bool is_open = open_menu && strcmp(open_panel_id, CLIPBOARD_PANEL_ID) == 0;
		snprintf(reply, reply_size, "%s %zu", is_open ? "open" : "closed", count);
		return true;
	}

	if (strcmp(method, "toggle") == 0 || strcmp(method, "summon") == 0 ||
	    strcmp(method, "hide") == 0) {
		if (argc != 2)
			return false;
		const char *id = canonical_panel_id(argv[1]);
		if (!id) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		if (strcmp(method, "hide") == 0) {
			if (open_menu && strcmp(open_panel_id, id) == 0)
				close_menu();
			g_strlcpy(reply, "ok", reply_size);
			return true;
		}
		if (strcmp(method, "toggle") == 0 && open_menu &&
		    strcmp(open_panel_id, id) == 0) {
			close_menu();
			g_strlcpy(reply, "ok", reply_size);
			return true;
		}
		bool ok = open_panel_by_id(focused, id);
		g_strlcpy(reply, ok ? "ok" : "unknown", reply_size);
		return true;
	}

	if (strcmp(method, "call") == 0) {
		if (argc != 3)
			return false;
		const char *id = argv[1];
		const char *fn = argv[2];
		if (strcmp(id, POWER_ID) == 0 && strcmp(fn, "togglePercentage") == 0) {
			power_toggle_percentage();
			g_strlcpy(reply, "ok", reply_size);
			return true;
		}
		if (strcmp(id, NETWORK_ID) == 0 && strcmp(fn, "showQr") == 0) {
			if (!open_menu || strcmp(open_panel_id, NETWORK_ID) != 0)
				open_panel_by_id(focused, NETWORK_ID);
			network_show_qr();
			g_strlcpy(reply, "ok", reply_size);
			return true;
		}
		if (strcmp(id, NETWORK_ID) == 0 && strcmp(fn, "speedTest") == 0) {
			if (!open_menu || strcmp(open_panel_id, NETWORK_ID) != 0)
				open_panel_by_id(focused, NETWORK_ID);
			network_speed_test();
			g_strlcpy(reply, "ok", reply_size);
			return true;
		}
		g_strlcpy(reply, "unknown", reply_size);
		return true;
	}

	if (strcmp(method, "togglePanelAt") == 0) {
		if (argc != 3)
			return false;
		const char *section = argv[1];
		if (strcmp(section, "left") != 0 && strcmp(section, "center") != 0 &&
		    strcmp(section, "right") != 0) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		char *end = NULL;
		long idx = strtol(argv[2], &end, 10);
		if (!end || *end || idx < 1 || idx > GROUP_LIMIT) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		dock_json *groups = member(layout, "layout");
		dock_json *list = member(groups, section);
		if (!dock_json_is_type(list, DOCK_JSON_ARRAY)) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		long seen = 0;
		const char *picked = NULL;
		size_t n = (size_t)dock_json_array_length(list);
		for (size_t i = 0; i < n; i++) {
			dock_json *item = dock_json_array_get_idx(list, i);
			const char *id = dock_json_is_type(item, DOCK_JSON_STRING) ?
				dock_json_get_string(item) : string(item, "id");
			if (!is_bar_panel_id(id))
				continue;
			seen++;
			if (seen == idx) {
				picked = canonical_panel_id(id);
				break;
			}
		}
		if (!picked) {
			g_strlcpy(reply, "unknown", reply_size);
			return true;
		}
		if (open_menu && strcmp(open_panel_id, picked) == 0)
			close_menu();
		else
			open_panel_by_id(focused, picked);
		g_strlcpy(reply, picked, reply_size);
		return true;
	}

	g_strlcpy(reply, "Function not found.", reply_size);
	return false;
}

static int exit_signal_pipe[2] = { -1, -1 };

static void on_exit_signal_trap(int signo)
{
	(void)signo;
	int saved = errno;
	char byte = 1;
	if (exit_signal_pipe[1] >= 0) {
		ssize_t ignored = write(exit_signal_pipe[1], &byte, 1);
		(void)ignored;
	}
	errno = saved;
}

static void on_exit_signal_fd(int fd, unsigned events, void *data)
{
	(void)events;
	(void)data;
	char buf[32];
	while (read(fd, buf, sizeof(buf)) > 0)
		;
	atom_quit(0);
}

static void install_exit_signals(void)
{
	if (pipe(exit_signal_pipe) != 0) {
		exit_signal_pipe[0] = exit_signal_pipe[1] = -1;
		return;
	}
	for (int i = 0; i < 2; i++) {
		int flags = fcntl(exit_signal_pipe[i], F_GETFL);
		if (flags >= 0)
			fcntl(exit_signal_pipe[i], F_SETFL, flags | O_NONBLOCK);
		fcntl(exit_signal_pipe[i], F_SETFD, FD_CLOEXEC);
	}
	if (atom_loop_watch(atom_main_loop(), exit_signal_pipe[0], ATOM_FD_READ,
	    on_exit_signal_fd, NULL) != 0) {
		close(exit_signal_pipe[0]);
		close(exit_signal_pipe[1]);
		exit_signal_pipe[0] = exit_signal_pipe[1] = -1;
		return;
	}
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_exit_signal_trap;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
}

static void cleanup_exit_signals(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_DFL;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	if (exit_signal_pipe[0] >= 0) {
		atom_loop_unwatch(atom_main_loop(), exit_signal_pipe[0]);
		close(exit_signal_pipe[0]);
		exit_signal_pipe[0] = -1;
	}
	if (exit_signal_pipe[1] >= 0) {
		close(exit_signal_pipe[1]);
		exit_signal_pipe[1] = -1;
	}
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "menu") == 0) {
		if (argc == 4 && strcmp(argv[2], "open") == 0)
			return dock_menu_send_prompt(argv[3]);
		if (argc == 3 && (strcmp(argv[2], "close") == 0 ||
		    strcmp(argv[2], "refresh") == 0 ||
		    strcmp(argv[2], "ping") == 0 ||
		    strcmp(argv[2], "status") == 0))
			return dock_menu_send_verb(argv[2], "");
		if ((argc == 3 || argc == 4) &&
		    (strcmp(argv[2], "toggle") == 0 || strcmp(argv[2], "summon") == 0)) {
			const char *route = argc == 4 ?
				(dock_menu_route_valid(argv[3]) ? argv[3] : NULL) : "root";
			if (!route) {
				fputs("usage: tam-dock menu toggle|summon [route] | open JSON | close | refresh | ping | status\n", stderr);
				return 2;
			}
			return dock_menu_send_verb(argv[2], route);
		}
		fputs("usage: tam-dock menu toggle|summon [route] | open JSON | close | refresh | ping | status\n", stderr);
		return 2;
	}
	if (argc > 1 && strcmp(argv[1], "shell") == 0)
		return dock_shell_send(argc - 2, argv + 2);
	if (argc > 1 && strcmp(argv[1], "clipboard") == 0) {
		if (argc == 3 && (strcmp(argv[2], "toggle") == 0 ||
		    strcmp(argv[2], "summon") == 0 || strcmp(argv[2], "hide") == 0)) {
			char *args[] = { argv[2], (char *)CLIPBOARD_PANEL_ID };
			return dock_shell_send(2, args);
		}
		if (argc == 3 && strcmp(argv[2], "clear") == 0) {
			char *args[] = { (char *)"clipboardClear" };
			return dock_shell_send(1, args);
		}
		if (argc == 3 && strcmp(argv[2], "status") == 0) {
			char *args[] = { (char *)"clipboardStatus" };
			return dock_shell_send(1, args);
		}
		fputs("usage: tam-dock clipboard toggle|summon|hide|clear|status\n", stderr);
		return 2;
	}
	bool control = false;
	const char *menu_path = getenv("TAMLINUX_MENU_DEFAULT");
	if (!menu_path)
		menu_path = "/usr/lib/tamlinux/current/share/tamlinux/menu/default.jsonc";
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			puts("tam-dock " DOCK_VERSION);
			return 0;
		}
		if (strcmp(argv[i], "--help") == 0) {
			puts("usage: tam-dock [--position top|bottom] [--menu FILE] [--menu-control]\n"
			     "       tam-dock menu toggle|summon [route] | open JSON | close | refresh | ping | status\n"
			     "       tam-dock shell <method> [arg1 [arg2]]");
			return 0;
		}
		if (strcmp(argv[i], "--position") == 0 && i + 1 < argc)
			edge_override = argv[++i];
		else if (strcmp(argv[i], "--menu") == 0 && i + 1 < argc)
			menu_path = argv[++i];
		else if (strcmp(argv[i], "--menu-control") == 0)
			control = true;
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
	settings_path = tam_xdg_path(TAM_XDG_CONFIG, "shell", "settings.json", false);
	const char *home = getenv("HOME");
	if (home && *home)
		hidden_path = tam_path_join(home, ".local/state/tamlinux/toggles/bar-off");
	output_selection = getenv("TAMLINUX_OUTPUT");
	const char *reserve = getenv("TAMLINUX_BAR_EXCLUSIVE");
	exclusive = !reserve || strcmp(reserve, "1") == 0;
	const char *extension = getenv("TAMLINUX_MENU_EXTENSION");
	g_autofree char *default_extension = tam_xdg_path(TAM_XDG_CONFIG, "menu", "extension.jsonc", false);
	catalog = menu_model_new(menu_path, extension && *extension ? extension : default_extension);
	int status = 1;
	const char *display = g_getenv("WAYLAND_DISPLAY");
	if (!display || !*display)
		g_setenv("WAYLAND_DISPLAY", "wayland-0", true);
	if (atom_init() == 0) {
		atom_outputs(NULL, 0);
		if (!*atom_error() && (!control || dock_menu_listen(handle_menu_cmd, open_prompt_menu, close_menu, handle_shell_cmd))) {
			struct atom_theme theme = *atom_theme_get();
			atom_theme_load_string(&theme, "[style]\n"
				"window.dock-bar.padding = 0\n"
				"window.dock-desktop-go.bg = #00000000\n"
				"window.dock-desktop-go.padding = 0\n"
				"box.dock-prompt-layout.bg = #00000000\n");
			if (control)
				atom_theme_load_string(&theme, "[style]\n"
					"window.dock-menu-overlay.bg = #00000000\n"
					"window.dock-menu-overlay.padding = 34\n"
					"box.dock-prompt-layout.bg = #00000000\n");
			atom_theme_set(&theme);
			menu_runtime_start(menu_results_changed);
			bar_widgets_start();
			version_widget_start();
			setlocale(LC_TIME, "");
			clock_start();
			weather_start(weather_changed);
			tides_start(tides_changed);
			agents_start(agents_changed);
			sysinfo_start(sysinfo_changed);
			network_start(network_changed);
			bluetooth_start(bluetooth_changed);
			audio_start(audio_changed);
		display_start(display_changed);
		monitor_start(monitor_changed);
		tray_start(tray_changed);
		power_start(power_changed);
		keyboard_board_start();
		disk_speedtest_start();
		clipboard_history_start(clipboard_panel_refresh);
			atom_keep_running_set(true);
			install_exit_signals();
			refresh_outputs(NULL);
			dock_desktop_start(desktop_go_click, refresh_desktop_selector);
			atom_loop_timer(atom_main_loop(), 1000, refresh_outputs, NULL);
			status = atom_run();
			cleanup_exit_signals();
		} else {
			if (*atom_error())
				fprintf(stderr, "tam-dock: cannot connect to Wayland: %s\n", atom_error());
			else
				fputs("tam-dock: could not start menu control listener\n", stderr);
		}
		dock_desktop_stop();
		dock_menu_stop();
		close_menu();
		menu_runtime_stop();
		clock_stop();
		keyboard_board_stop();
		weather_stop();
		tides_stop();
		agents_stop();
		sysinfo_stop();
		network_stop();
		bluetooth_stop();
		audio_stop();
		display_stop();
		monitor_stop();
		tray_stop();
		power_stop();
		disk_speedtest_stop();
		clipboard_panel_shutdown();
		clipboard_history_stop();
		keyboard_layout_stop();
		atom_shutdown();
		bar_widgets_stop();
		version_widget_stop();
	}
	menu_model_free(catalog);
	dock_json_put(layout);
	free(hidden_path);
	free(layout_path);
	free(settings_path);
	dock_json_put(settings);
	return status;
}

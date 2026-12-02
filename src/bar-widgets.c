/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bar-widgets.h"

#include <glib.h>
#include <string.h>
#include <tam.h>

enum { TAG_COUNT = 9, TAG_MASK = (1 << TAG_COUNT) - 1,
	MAX_TAG_ROWS = 64, RESULT_LIMIT = 16384, PROBE_TIMEOUT = 2500 };

enum indicator_id { RECORDING, REMINDER, NIGHTLIGHT, DND, STAY_AWAKE, INDICATOR_COUNT };
enum state { UNAVAILABLE, INACTIVE, ACTIVE };

struct indicator {
	const char *id, *label;
	const char *icon, *active_tip, *inactive_tip;
	const char *probe[5];
	enum state state;
	tam_exec_proc_t *job, *action;
	bool refresh;
	char tip[256];
};

/* Icons match the Quickshell dock's BarIndicator activeText/inactiveText
 * (archived indicator QML under tamlinux/scratch/.../shell/bar/indicators):
 * each indicator uses one Nerd Font glyph for both states, with the
 * English label kept as the hover tooltip instead of button text. */
static struct indicator indicators[] = {
	[RECORDING] = { "ScreenRecording", "Record",
		"\xf3\xb0\xbb\x82" /* 󰻂 */,
		"Stop recording", "Screen recording",
		{ "tam-capture-screenrecording", "--status" } },
	[REMINDER] = { "Reminder", "Reminder",
		"\xf3\xb0\xa2\x8c" /* 󰢌 */,
		NULL, NULL,
		{ "tam-reminder", "show", "--json" } },
	[NIGHTLIGHT] = { "NightLight", "Night Light",
		"\xf3\xb0\x94\x8e" /* 󰔎 */,
		"Day Light", "Night Light",
		{ "tam-toggle-nightlight", "--status" } },
	[DND] = { "Dnd", "DND",
		"\xf3\xb0\x82\x9b" /* 󰂛 */,
		"Allow Notifications", "Silence Notifications",
		{ "tam-shell", "notifications", "dndState" } },
	[STAY_AWAKE] = { "StayAwake", "Stay Awake",
		"\xf3\xb0\x85\xb6" /* 󰅶 */,
		"Allow Idle Lock", "Stay Awake",
		{ "tam-toggle-idle", "status" } },
};

static const char *indicator_tip(struct indicator *indicator)
{
	/* Reminder carries its tooltip in the probe payload (like the QML
	 * indicator); the others use fixed per-state strings. */
	if (indicator == &indicators[REMINDER])
		return indicator->tip[0] ? indicator->tip : indicator->label;
	return indicator->state == ACTIVE ? indicator->active_tip : indicator->inactive_tip;
}

struct tag_state {
	unsigned view, occupied;
};

struct view {
	atom_widget *group, *buttons[TAG_COUNT];
	char *output;
	int rendered[TAG_COUNT];
	const bool *reveal, *frozen;
	atom_cb recording_menu;
	void *data;
};

static tam_loop_t *loop;
static int timer;
static GPtrArray *views;
static GHashTable *tags;
static tam_exec_proc_t *tags_job, *dispatch_job;
static bool tags_refresh, always_show;
static unsigned order[INDICATOR_COUNT], order_count;
static uint64_t next_probe;

static bool valid_output(const char *name)
{
	return *name && strlen(name) < 64 && !strpbrk(name, " \t\r\n");
}

static bool mask_read(const char *text, unsigned *value)
{
	if (!*text)
		return false;
	unsigned mask = 0;
	for (; *text; text++) {
		if (*text < '0' || *text > '9')
			return false;
		mask = mask * 10 + (unsigned)(*text - '0');
		if (mask > TAG_MASK)
			return false;
	}
	*value = mask;
	return true;
}

static GHashTable *parse_tags(const char *text)
{
	GHashTable *snapshot = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i] && !lines[i + 1])
			break;
		g_auto(GStrv) fields = g_strsplit(lines[i], "\t", -1);
		if (i >= MAX_TAG_ROWS || strcmp(fields[0], "tag") != 0)
			goto invalid;
		const char *monitor = NULL, *view = NULL, *occupied = NULL;
		for (size_t j = 1; fields[j]; j++) {
			if (g_str_has_prefix(fields[j], "monitor=") && !monitor)
				monitor = fields[j] + 8;
			else if (g_str_has_prefix(fields[j], "view=") && !view)
				view = fields[j] + 5;
			else if (g_str_has_prefix(fields[j], "occupied=") && !occupied)
				occupied = fields[j] + 9;
			else if (!g_str_has_prefix(fields[j], "prev_view=") &&
			    !g_str_has_prefix(fields[j], "focused="))
				goto invalid;
		}
		if (!monitor || !view || !occupied)
			goto invalid;
		g_autofree char *name = g_strcompress(monitor);
		struct tag_state state;
		if (!valid_output(name) || g_hash_table_contains(snapshot, name) ||
		    !mask_read(view, &state.view) || !state.view ||
		    !mask_read(occupied, &state.occupied))
			goto invalid;
		g_hash_table_insert(snapshot, g_steal_pointer(&name), g_memdup2(&state, sizeof(state)));
	}
	return snapshot;
invalid:
	g_hash_table_unref(snapshot);
	return NULL;
}

static bool complete(const tam_exec_result_t *res)
{
	return !res->error && !res->timed_out && !res->truncated;
}

static const char *result_text(const tam_exec_result_t *res)
{
	if (!complete(res) || res->exit_code || !res->stdout_buf ||
	    memchr(res->stdout_buf, 0, res->stdout_len))
		return NULL;
	return res->stdout_buf;
}

static void tags_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	tam_exec_finish(tags_job);
	tags_job = NULL;
	const char *text = result_text(res);
	g_clear_pointer(&tags, g_hash_table_unref);
	if (text && (!*text || g_str_has_suffix(text, "\n")))
		tags = parse_tags(text);
	bar_widgets_update();
}

static void dispatch_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	tam_exec_finish(dispatch_job);
	dispatch_job = NULL;
	if (complete(res) && res->exit_code == 0)
		tags_refresh = true;
}

static enum state indicator_state(struct indicator *indicator, tam_exec_result_t *res)
{
	if (indicator == &indicators[RECORDING] && complete(res) &&
	    (res->exit_code == 0 || res->exit_code == 1))
		return res->exit_code == 0 ? ACTIVE : INACTIVE;
	const char *text = result_text(res);
	if (!text)
		return UNAVAILABLE;
	if (indicator == &indicators[DND]) {
		g_autofree char *value = g_strdup(text);
		g_strstrip(value);
		return !strcmp(value, "on") ? ACTIVE : !strcmp(value, "off") ? INACTIVE : UNAVAILABLE;
	}
	dock_json *doc = dock_json_parse_n(text, res->stdout_len, 0);
	if (!doc)
		return UNAVAILABLE;
	dock_json *value = NULL;
	enum state state = UNAVAILABLE;
	if (indicator == &indicators[REMINDER]) {
		if (dock_json_object_get_ex(doc, "count", &value) &&
		    dock_json_is_type(value, DOCK_JSON_INT) && dock_json_get_int64(value) >= 0)
			state = dock_json_get_int64(value) ? ACTIVE : INACTIVE;
		indicator->tip[0] = 0;
		if (dock_json_object_get_ex(doc, "tooltip", &value) &&
		    dock_json_is_type(value, DOCK_JSON_STRING)) {
			size_t len = dock_json_get_string_len(value);
			if (len >= sizeof(indicator->tip))
				len = sizeof(indicator->tip) - 1;
			memcpy(indicator->tip, dock_json_get_string(value), len);
			indicator->tip[len] = 0;
		}
	} else if (dock_json_object_get_ex(doc, "enabled", &value) &&
	    dock_json_is_type(value, DOCK_JSON_BOOL)) {
		state = dock_json_get_boolean(value) ? ACTIVE : INACTIVE;
	}
	dock_json_put(doc);
	return state;
}

static void indicator_done(tam_exec_result_t *res, void *data)
{
	struct indicator *indicator = data;
	tam_exec_finish(indicator->job);
	indicator->job = NULL;
	if (!indicator->action && !indicator->refresh)
		indicator->state = indicator_state(indicator, res);
	bar_widgets_update();
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	struct indicator *indicator = data;
	tam_exec_finish(indicator->action);
	indicator->action = NULL;
	indicator->refresh = true;
	bar_widgets_update();
}

static tam_exec_proc_t *start_job(const char *const *argv, int timeout,
	tam_exec_done_fn done, void *data)
{
	tam_exec_opts_t opts = { .timeout_ms = timeout, .max_output = RESULT_LIMIT };
	return tam_exec_start(loop, argv, &opts, done, data);
}

static bool advance(void *unused)
{
	(void)unused;
	tam_loop_iterate(loop, 0);
	if (tags_refresh && !tags_job && !dispatch_job) {
		tags_refresh = false;
		const char *argv[] = { "tam-pane", "msg", "tags", NULL };
		tags_job = start_job(argv, PROBE_TIMEOUT, tags_done, NULL);
		if (!tags_job) {
			g_clear_pointer(&tags, g_hash_table_unref);
			bar_widgets_update();
		}
	}
	bool pending = tags_job || dispatch_job || tags_refresh;
	for (size_t i = 0; i < INDICATOR_COUNT; i++) {
		struct indicator *indicator = &indicators[i];
		if (indicator->refresh && !indicator->job && !indicator->action) {
			indicator->refresh = false;
			indicator->job = start_job(indicator->probe, PROBE_TIMEOUT, indicator_done, indicator);
			if (!indicator->job) {
				indicator->state = UNAVAILABLE;
				bar_widgets_update();
			}
		}
		pending |= indicator->job || indicator->action || indicator->refresh;
	}
	if (!pending)
		timer = 0;
	return pending;
}

static void schedule(void)
{
	if (loop && !timer)
		timer = atom_loop_timer(atom_main_loop(), 20, advance, NULL);
}

void bar_widgets_start(void)
{
	struct atom_theme theme = *atom_theme_get();
	atom_theme_load_string(&theme, "[style]\n"
		"button.workspace-active.pad-x = 5\n"
		"button.workspace-active.bg = accent-bg\n"
		"button.workspace-active.fg = accent\n"
		"button.workspace-occupied.pad-x = 5\n"
		"button.workspace-empty.pad-x = 5\n"
		"button.workspace-empty.bg = #00000000\n"
		"button.workspace-empty.border = #00000000\n");
	atom_theme_set(&theme);
	loop = tam_loop_new();
	views = g_ptr_array_new();
	bar_widgets_settings(NULL);
}

void bar_widgets_stop(void)
{
	if (timer) {
		atom_loop_timer_cancel(atom_main_loop(), timer);
		timer = 0;
	}
	g_clear_pointer(&tags_job, tam_exec_finish);
	g_clear_pointer(&dispatch_job, tam_exec_finish);
	for (size_t i = 0; i < INDICATOR_COUNT; i++) {
		g_clear_pointer(&indicators[i].job, tam_exec_finish);
		g_clear_pointer(&indicators[i].action, tam_exec_finish);
		indicators[i].refresh = false;
	}
	g_clear_pointer(&loop, tam_loop_free);
	g_clear_pointer(&tags, g_hash_table_unref);
	g_clear_pointer(&views, g_ptr_array_unref);
}

void bar_widgets_settings(dock_json *settings)
{
	dock_json *items = NULL, *always = NULL;
	dock_json_object_get_ex(settings, "items", &items);
	if (!dock_json_is_type(items, DOCK_JSON_ARRAY) || !dock_json_array_length(items))
		dock_json_object_get_ex(settings, "indicators", &items);
	size_t count = dock_json_is_type(items, DOCK_JSON_ARRAY) ? dock_json_array_length(items) : 0;
	dock_json_object_get_ex(settings, "alwaysShow", &always);
	next_probe = 0;
	always_show = dock_json_is_type(always, DOCK_JSON_BOOL) && dock_json_get_boolean(always);
	order_count = 0;
	unsigned seen = 0;
	for (size_t i = 0; i < (count ? count : INDICATOR_COUNT); i++) {
		dock_json *entry = count ? dock_json_array_get_idx(items, i) : NULL;
		if (dock_json_is_type(entry, DOCK_JSON_OBJECT))
			dock_json_object_get_ex(entry, "id", &entry);
		const char *id = count ?
			(dock_json_is_type(entry, DOCK_JSON_STRING) ? dock_json_get_string(entry) : "") :
			indicators[i].id;
		for (unsigned j = 0; j < INDICATOR_COUNT; j++) {
			if (!(seen & (1u << j)) && !strcmp(id, indicators[j].id)) {
				order[order_count++] = j;
				seen |= 1u << j;
				break;
			}
		}
	}
}

void bar_widgets_refresh(bool indicators_now)
{
	if (!views)
		return;
	bool workspaces = false, have_indicators = false;
	for (guint i = 0; i < views->len; i++) {
		struct view *view = g_ptr_array_index(views, i);
		workspaces |= view->output != NULL;
		have_indicators |= view->output == NULL;
	}
	if (!indicators_now && workspaces)
		tags_refresh = true;
	uint64_t now = atom_now_ms();
	if (have_indicators && (indicators_now || now >= next_probe)) {
		next_probe = now + 5000;
		for (size_t i = 0; i < order_count; i++)
			if (!indicators[order[i]].job && !indicators[order[i]].action)
				indicators[order[i]].refresh = true;
	}
	schedule();
}

static void update_view(struct view *view)
{
	if (view->output) {
		const struct tag_state *state = tags ? g_hash_table_lookup(tags, view->output) : NULL;
		for (unsigned i = 0; i < TAG_COUNT; i++) {
			atom_widget *button = view->buttons[i];
			unsigned bit = 1u << i;
			bool active = state && (state->view & bit);
			bool occupied = state && (state->occupied & bit);
			int appearance = !state ? 0 : active ? 3 : occupied ? 2 : 1;
			if (appearance == view->rendered[i])
				continue;
			view->rendered[i] = appearance;
			char label[32];
			if (view->reveal)
				g_snprintf(label, sizeof(label), active ? "[%u]" : occupied ? "%u·" : "%u", i + 1);
			else
				g_snprintf(label, sizeof(label), active ? "Workspace %u (active)" :
					occupied ? "Workspace %u (occupied)" : "Workspace %u", i + 1);
			atom_button_text_set(button, label);
			atom_style(button, active ? "workspace-active" :
				occupied ? "workspace-occupied" : "workspace-empty");
			atom_disabled_set(button, !state);
		}
		return;
	}
	if (view->frozen && *view->frozen)
		return;
	bool visible = false;
	for (size_t i = 0; i < order_count; i++) {
		struct indicator *indicator = &indicators[order[i]];
		atom_widget *button = view->buttons[i];
		bool show = !view->reveal || always_show || *view->reveal || indicator->state == ACTIVE;
		atom_visible_set(button, show);
		atom_disabled_set(button, indicator->state == UNAVAILABLE || indicator->action);
		if ((int)indicator->state != view->rendered[i]) {
			view->rendered[i] = indicator->state;
			atom_style(button, indicator->state == ACTIVE ? "accent" : "flat");
		}
		/* atom copies tooltip text, so passing the probe-derived
		 * reminder buffer here is safe. */
		atom_tooltip_set(button, indicator_tip(indicator));
		visible |= show && button;
	}
	atom_visible_set(view->group, visible);
}

void bar_widgets_update(void)
{
	for (guint i = 0; views && i < views->len; i++)
		update_view(g_ptr_array_index(views, i));
}

static void destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct view *view = data;
	if (views)
		g_ptr_array_remove_fast(views, view);
	g_free(view->output);
	g_free(view);
}

static void workspace_clicked(atom_widget *button, void *data)
{
	struct view *view = data;
	if (!tags || !g_hash_table_contains(tags, view->output) ||
	    !valid_output(view->output) || dispatch_job)
		return;
	for (unsigned i = 0; i < TAG_COUNT; i++) {
		if (button != view->buttons[i])
			continue;
		char tag[] = { (char)('1' + i), 0 };
		const char *argv[] = { "tam-pane", "msg", "dispatch", "tag", "view", tag, view->output, NULL };
		dispatch_job = start_job(argv, PROBE_TIMEOUT, dispatch_done, NULL);
		schedule();
		return;
	}
}

bool bar_widgets_recording_idle(atom_widget *widget)
{
	return widget && atom_data_get(widget) == &indicators[RECORDING] &&
		indicators[RECORDING].state == INACTIVE;
}

static void indicator_clicked(atom_widget *button, void *data)
{
	struct view *view = data;
	struct indicator *indicator = atom_data_get(button);
	if (indicator->state == UNAVAILABLE || indicator->action)
		return;
	const char *argv[5] = { indicator->probe[0], NULL };
	int deadline = 5000;
	switch (indicator - indicators) {
	case RECORDING:
		if (bar_widgets_recording_idle(button)) {
			view->recording_menu(button, view->data);
			return;
		}
		argv[1] = "--stop-recording";
		deadline = 600000;
		break;
	case REMINDER:
		argv[1] = indicator->state == ACTIVE ? "show" : "-i";
		deadline = 600000;
		break;
	case DND:
		argv[1] = "notifications";
		argv[2] = "toggleDnd";
		break;
	case STAY_AWAKE:
		argv[1] = "toggle";
		break;
	case NIGHTLIGHT:
		break;
	}
	indicator->action = start_job(argv, deadline, action_done, indicator);
	bar_widgets_update();
	schedule();
}

bool bar_widgets_supported(const char *id)
{
	return !strcmp(id, "fred.workspaces") || !strcmp(id, "tamlinux.indicators");
}

atom_widget *bar_widgets_add(atom_widget *parent, const char *id, const char *output,
	const bool *reveal, const bool *frozen, atom_cb recording_menu, void *data)
{
	bool workspace = !strcmp(id, "fred.workspaces");
	struct view *view = g_new0(struct view, 1);
	view->group = atom_box_add(parent, reveal ? ATOM_HORIZONTAL : ATOM_VERTICAL);
	if (!view->group || atom_on(view->group, ATOM_DESTROY, destroyed, view) != 0) {
		atom_del(view->group);
		g_free(view);
		return NULL;
	}
	view->output = workspace ? g_strdup(output) : NULL;
	view->reveal = reveal;
	view->frozen = frozen;
	view->recording_menu = recording_menu;
	view->data = data;
	for (size_t i = 0; i < TAG_COUNT; i++)
		view->rendered[i] = -1;
	atom_box_padding_set(view->group, 0);
	atom_box_spacing_set(view->group, 2);
	atom_style(view->group, "dock-widget-group");
	size_t count = workspace ? TAG_COUNT : order_count;
	for (size_t i = 0; i < count; i++) {
		struct indicator *indicator = workspace ? NULL : &indicators[order[i]];
		atom_widget *button = atom_button_add(view->group, indicator ? indicator->icon : "");
		view->buttons[i] = button;
		if (button && indicator)
			atom_data_set(button, indicator);
		else if (button && reveal)
			atom_min_size(button, 30, 0);
		if (button)
			atom_on(button, ATOM_CLICKED, workspace ? workspace_clicked : indicator_clicked, view);
	}
	g_ptr_array_add(views, view);
	update_view(view);
	return view->group;
}

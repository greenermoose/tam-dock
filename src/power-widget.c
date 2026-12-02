/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "power-widget.h"
#include "dock-util.h"
#include "dock-data.h"
#include <sys/param.h>
#include "power-profiles.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

#define POWER_VERSION "0.3.9"
#define STATUS_POLL_MS 5000
#define PANEL_POLL_MS 2000
#define OUTPUT_LIMIT 1048576
#define PROFILE_LIMIT 16

/* Stock glyph tables from Model.js (Nerd Font icon font). */
static const char *charging_icons[10] = {
	"\xf3\xb0\xa2\x9c", "\xf3\xb0\x82\x86", "\xf3\xb0\x82\x87",
	"\xf3\xb0\x82\x88", "\xf3\xb0\xa2\x9d", "\xf3\xb0\x82\x89",
	"\xf3\xb0\xa2\x9e", "\xf3\xb0\x82\x8a", "\xf3\xb0\x82\x8b",
	"\xf3\xb0\x82\x85",
};
static const char *default_icons[10] = {
	"\xf3\xb0\x81\xba", "\xf3\xb0\x81\xbb", "\xf3\xb0\x81\xbc",
	"\xf3\xb0\x81\xbd", "\xf3\xb0\x81\xbe", "\xf3\xb0\x81\xbf",
	"\xf3\xb0\x82\x80", "\xf3\xb0\x82\x81", "\xf3\xb0\x82\x82",
	"\xf3\xb0\x81\xb9",
};
#define GLYPH_FULL "\xf3\xb0\x82\x85"
#define GLYPH_UNKNOWN "\xf3\xb0\x82\x84"
#define GLYPH_SAVER "\xf3\xb0\x8c\xaa"
#define GLYPH_BALANCED "\xf3\xb0\x8a\x9a"
#define GLYPH_PERFORMANCE "\xf3\xb0\x93\x85"

enum power_state {
	POWER_UNKNOWN = 0,
	POWER_CHARGING,
	POWER_DISCHARGING,
	POWER_FULL,
	POWER_HOLDING,
};

enum job_kind {
	JOB_NONE = 0,
	JOB_BATTERY,
	JOB_ACTION,
	JOB_LAST = JOB_ACTION
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	void (*close_cb)(void);
	int poll_timer;
};

static void (*changed_cb)(void);
static bool enabled;
static bool offline;
static bool show_percentage;
static char *tooltip;
static char glyph_buf[64];
static bool present;
static enum power_state state;
static int percentage; /* 0..100, -1 when unknown */
static char rate[64];
static char size_wh[64];
static char time_left[64];
static char cycles[64];
static char threshold[64];
static char *profiles[PROFILE_LIMIT];
static size_t profile_count;
static char active_profile[64];
static long profile_cursor;
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_LAST + 1];
static int status_timer;
static char *spawn_count_env;

/* ---------- pure helpers (unit-tested) ---------- */

static int clamp_index(int index, size_t length)
{
	if (length == 0)
		return 0;
	if (index < 0)
		return 0;
	if ((size_t)index >= length)
		return (int)length - 1;
	return index;
}

/* Parses `tam-battery-status --shell` output. Empty input clears presence;
 * garbage lines are ignored. Returns true when a battery is present. */
static bool parse_battery(const char *raw)
{
	present = false;
	state = POWER_UNKNOWN;
	percentage = -1;
	rate[0] = size_wh[0] = time_left[0] = cycles[0] = threshold[0] = '\0';
	if (!raw || !*raw)
		return false;
	bool seen = false;
	DOCK_OWNED(string_list) lines = dock_split(raw, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		char *tab = strchr(lines[i], '\t');
		if (!tab || tab == lines[i])
			continue;
		*tab = '\0';
		const char *key = lines[i];
		const char *value = tab + 1;
		while (*value == ' ' || *value == '\t')
			value++;
		/* Trim one trailing carriage return or whitespace run. */
		DOCK_OWNED(char) *copy = dock_duplicate(value);
		dock_chomp(copy);
		value = copy;
		if (!strcmp(key, "percentage")) {
			long v = 0;
			char *end = NULL;
			v = strtol(value, &end, 10);
			if (end != value) {
				percentage = (int)(v < 0 ? 0 : v > 100 ? 100 : v);
				seen = true;
			}
		} else if (!strcmp(key, "state")) {
			seen = true;
			if (!strcmp(value, "charging"))
				state = POWER_CHARGING;
			else if (!strcmp(value, "discharging"))
				state = POWER_DISCHARGING;
			else if (!strcmp(value, "fully-charged"))
				state = POWER_FULL;
			else if (!strcmp(value, "holding") ||
			    !strcmp(value, "pending-charge"))
				state = POWER_HOLDING;
			else
				state = POWER_UNKNOWN;
		} else if (!strcmp(key, "rate")) {
			dock_copy(rate, value, sizeof(rate));
			seen = true;
		} else if (!strcmp(key, "size")) {
			dock_copy(size_wh, value, sizeof(size_wh));
			seen = true;
		} else if (!strcmp(key, "time")) {
			dock_copy(time_left, value, sizeof(time_left));
			seen = true;
		} else if (!strcmp(key, "cycles")) {
			dock_copy(cycles, value, sizeof(cycles));
			seen = true;
		} else if (!strcmp(key, "threshold")) {
			dock_copy(threshold, value, sizeof(threshold));
			seen = true;
		}
	}
	present = seen;
	if (!present) {
		state = POWER_UNKNOWN;
		percentage = -1;
	}
	return present;
}

/* Snap the cursor to the active profile when the panel opens, mirroring
 * the stock panel's onOpened handler. Refreshes preserve the cursor. */
static void snap_cursor_to_active(void)
{
	for (size_t i = 0; i < profile_count; i++) {
		if (!strcmp(profiles[i], active_profile)) {
			profile_cursor = (long)i;
			return;
		}
	}
}

static bool discharging(void)
{
	return state == POWER_DISCHARGING;
}

static bool threshold_active(void)
{
	return state == POWER_HOLDING;
}

static double fraction(void)
{
	if (percentage < 0)
		return 0.0;
	return (double)percentage / 100.0;
}

static bool battery_full(void)
{
	return state == POWER_FULL || (!discharging() && fraction() >= 1.0);
}

static const char *battery_glyph(void)
{
	if (!present || percentage < 0)
		return GLYPH_UNKNOWN;
	int index = percentage * 10 / 100;
	if (index < 0)
		index = 0;
	if (index > 9)
		index = 9;
	if (threshold_active())
		return default_icons[index];
	if (state == POWER_FULL)
		return GLYPH_FULL;
	if (!discharging())
		return charging_icons[index];
	return default_icons[index];
}

static const char *profile_glyph(const char *name)
{
	if (!strcmp(name, "power-saver"))
		return GLYPH_SAVER;
	if (!strcmp(name, "balanced"))
		return GLYPH_BALANCED;
	if (!strcmp(name, "performance"))
		return GLYPH_PERFORMANCE;
	return GLYPH_UNKNOWN;
}

static const char *mode_label(void)
{
	if (!present)
		return "";
	if (threshold_active())
		return "Threshold";
	if (discharging())
		return "On battery";
	if (!discharging() && fraction() >= 1.0)
		return "Fully charged";
	return "Charging";
}

static void clear_profiles(void)
{
	for (size_t i = 0; i < profile_count; i++)
		free(profiles[i]);
	profile_count = 0;
	active_profile[0] = '\0';
	profile_cursor = 0;
}

static void publish(void);
static void render_panel(void);

static char *build_tooltip(void)
{
	if (!present)
		return NULL;
	DOCK_OWNED(char) *head = percentage >= 0 ?
		dock_format("Battery %d%% · %s", percentage, mode_label()) :
		dock_format("Battery · %s", mode_label());
	DOCK_OWNED(char) *detail = NULL;
	if (threshold_active() && threshold[0])
		detail = dock_format("Holding at %s", threshold);
	else if (time_left[0] && !battery_full())
		detail = dock_format("%s %s", time_left,
			discharging() ? "left" : "to full");
	else if (rate[0] && !battery_full())
		detail = dock_duplicate(rate);
	if (detail)
		return dock_format("%s\n%s", head, detail);
	return dock_take_string(&head);
}

static void publish(void)
{
	dock_copy(glyph_buf, battery_glyph(), sizeof(glyph_buf));
	free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

bool power_visible(void)
{
	return present;
}

const char *power_label(void)
{
	if (present && show_percentage && percentage >= 0) {
		static char text[80];
		snprintf(text, sizeof(text), "%d%% %s", percentage, glyph_buf);
		return text;
	}
	return glyph_buf;
}

const char *power_tooltip(void)
{
	return tooltip ? tooltip :
		"No battery\n\ntamlinux.power v" POWER_VERSION;
}

/* ---------- closed-env spawn ---------- */

static char **closed_env_argv(void)
{
	static const char *const keys[] = {
		"HOME", "LC_ALL", "LANG", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY",
		"TAM_PANE_SOCKET", "DBUS_SESSION_BUS_ADDRESS",
		"DBUS_SYSTEM_BUS_ADDRESS", NULL
	};
	return dock_closed_env(keys);
}

static void bump_spawn(void)
{
	if (!spawn_count_env)
		return;
	const char *cur = getenv(spawn_count_env);
	int n = cur ? atoi(cur) : 0;
	DOCK_OWNED(char) *next = dock_format("%d", n + 1);
	setenv(spawn_count_env, next, true);
}

static void clear_job(enum job_kind kind)
{
	DOCK_CLEAR(&jobs[kind], tam_exec_finish);
}

/* Closed-env poll, mirroring the display widget. Falls back to the bare
 * command name when no absolute helper path resolves: the closed PATH
 * still carries /usr/bin for packaged helpers. */
static bool start_helper(enum job_kind kind, const char *command,
	const char *const extra[], tam_exec_done_fn done, void *data,
	int timeout_ms)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	DOCK_OWNED(char) *resolved = tam_which(command);
	DOCK_OWNED(string_list) env = closed_env_argv();
	dock_list *argv = dock_list_new(NULL);
	for (size_t i = 0; env[i]; i++)
		dock_list_add(argv, env[i]);
	dock_list_add(argv, resolved ? resolved : (char *)command);
	if (extra) {
		for (size_t i = 0; extra[i]; i++)
			dock_list_add(argv, (char *)extra[i]);
	}
	dock_list_add(argv, NULL);
	tam_exec_opts_t opts = {
		.timeout_ms = timeout_ms,
		.max_output = OUTPUT_LIMIT
	};
	jobs[kind] = tam_exec_start(atom_main_loop(), (const char *const *)argv->data,
		&opts, done, data);
	dock_list_free(argv);
	return jobs[kind] != NULL;
}

/* ---------- live polls ---------- */

static const char *response_text(tam_exec_result_t *res)
{
	if (!res || res->exit_code || res->error || res->timed_out ||
	    res->truncated ||
	    (res->stdout_buf && memchr(res->stdout_buf, 0, res->stdout_len)))
		return NULL;
	return res->stdout_buf ? res->stdout_buf : "";
}

static void battery_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_BATTERY);
	const char *text = response_text(res);
	if (!text)
		return;
	DOCK_OWNED(char) *raw = strndup(text, res->stdout_len);
	/* Keep the last known reading when a refresh returns nothing,
	 * which happens around AC plug/unplug transitions. */
	if (!*raw)
		return;
	parse_battery(raw);
	publish();
	if (open_panel)
		render_panel();
}

static void update_profiles(const struct dock_profiles *current)
{
	long previous = profile_cursor;
	clear_profiles();
	for (size_t i = 0; i < current->count && i < sizeof profiles / sizeof *profiles; ++i)
		profiles[profile_count++] = dock_duplicate(current->names[i]);
	dock_copy(active_profile, current->active, sizeof active_profile);
	profile_cursor = clamp_index((int)previous, profile_count);
}

static void profiles_changed(void)
{
	update_profiles(dock_profiles_current());
	publish();
	if (open_panel)
		render_panel();
}

static void poll_battery(void)
{
	if (offline || !enabled)
		return;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-battery-status");
	const char *argv0 = helper ? helper : "/usr/bin/tamlinux/tam-battery-status";
	const char *const extra[] = { "--shell", NULL };
	start_helper(JOB_BATTERY, argv0, extra, battery_done, NULL, 5000);
}

static void poll_profiles(void)
{
	if (!offline && enabled)
		dock_profiles_refresh();
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_ACTION);
	power_refresh();
}

static bool status_tick(void *unused)
{
	(void)unused;
	if (!enabled || offline)
		return false;
	poll_battery();
	poll_profiles();
	return true;
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline)
		return true;
	poll_battery();
	poll_profiles();
	return true;
}

/* ---------- offline fixture ---------- */

static bool load_fixture(void)
{
	const char *path = getenv("TAMLINUX_POWER_FIXTURE");
	if (!path || !*path)
		return false;
	dock_json *doc = dock_json_read_file(path, OUTPUT_LIMIT,
		DOCK_JSON_OBJECT, NULL);
	if (!doc)
		return false;
	/* No "battery" member means no battery on the fixture machine. */
	dock_json *bat = dock_json_member(doc, "battery");
	if (!dock_json_is_type(bat, DOCK_JSON_OBJECT)) {
		present = false;
		state = POWER_UNKNOWN;
		percentage = -1;
		clear_profiles();
		dock_json_put(doc);
		publish();
		return true;
	}
	DOCK_OWNED(char) *raw = dock_format(
		"percentage\t%s\nstate\t%s\nrate\t%s\nsize\t%s\n"
		"time\t%s\ncycles\t%s\nthreshold\t%s\n",
		dock_json_str(bat, "percentage", ""),
		dock_json_str(bat, "state", ""),
		dock_json_str(bat, "rate", ""),
		dock_json_str(bat, "size", ""),
		dock_json_str(bat, "time", ""),
		dock_json_str(bat, "cycles", ""),
		dock_json_str(bat, "threshold", ""));
	parse_battery(raw);
	dock_json *profs = dock_json_member(doc, "profiles");
	long previous = profile_cursor;
	clear_profiles();
	if (dock_json_is_type(profs, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(profs);
		for (size_t i = 0; i < n && i < PROFILE_LIMIT; i++) {
			const char *name = dock_json_get_string(
				dock_json_array_get_idx(profs, i));
			if (!name || !*name)
				continue;
			profiles[profile_count++] = dock_duplicate(name);
		}
		dock_copy(active_profile,
			dock_json_str(doc, "active_profile", ""),
			sizeof(active_profile));
		profile_cursor = clamp_index((int)previous, profile_count);
	}
	dock_json_put(doc);
	publish();
	return true;
}

/* ---------- actions ---------- */

void power_toggle_percentage(void)
{
	if (!present)
		return;
	show_percentage = !show_percentage;
	if (offline) {
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	if (power_request_save()) {
		publish();
		if (open_panel)
			render_panel();
	}
}

static void set_profile(const char *profile)
{
	if (!profile || !*profile || !present)
		return;
	if (offline) {
		dock_copy(active_profile, profile, sizeof(active_profile));
		for (size_t i = 0; i < profile_count; i++) {
			if (!strcmp(profiles[i], profile)) {
				profile_cursor = (long)i;
				break;
			}
		}
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-powerprofiles-set");
	const char *argv0 = helper ? helper : "/usr/bin/tamlinux/tam-powerprofiles-set";
	const char *source = discharging() ? "battery" : "ac";
	const char *argv[] = { argv0, source, profile, NULL };
	bump_spawn();
	tam_exec_opts_t opts = {
		.timeout_ms = 5000,
		.max_output = OUTPUT_LIMIT
	};
	DOCK_OWNED(string_list) env = closed_env_argv();
	dock_list *full = dock_list_new(NULL);
	for (size_t i = 0; env[i]; i++)
		dock_list_add(full, env[i]);
	for (size_t i = 0; argv[i]; i++)
		dock_list_add(full, (char *)argv[i]);
	dock_list_add(full, NULL);
	jobs[JOB_ACTION] = tam_exec_start(atom_main_loop(),
		(const char *const *)full->data, &opts, action_done, NULL);
	dock_list_free(full);
}

static void profile_clicked(atom_widget *button, void *data)
{
	(void)button;
	set_profile(data);
}

static void toggle_clicked(atom_widget *button, void *data)
{
	(void)button;
	(void)data;
	power_toggle_percentage();
}

/* ---------- settings persistence ---------- */

dock_json *power_settings_values(void)
{
	dock_json *values = dock_json_new_object();
	dock_json_object_add(values, "showPercentage",
		dock_json_new_boolean(show_percentage));
	return values;
}

/* Mirrors tray_save_settings: deep-copy the settings doc, replace the
 * power entry keys, and write atomically. */
bool power_save_settings(const char *path, dock_json *doc,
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
	dock_json *entry = dock_json_member(entries, POWER_ID);
	if (!dock_json_is_type(entry, DOCK_JSON_OBJECT)) {
		entry = dock_json_new_object();
		dock_json_object_add(entries, POWER_ID, entry);
		dock_json_object_add(entry, "id",
			dock_json_new_string(POWER_ID));
	}
	dock_json_object_foreach(values, key, value) {
		if (!strcmp(key, "id"))
			continue;
		dock_json_object_add(entry, key, dock_json_get(value));
	}
	DOCK_OWNED(char) *bytes = dock_format("%s\n", dock_json_format(next, DOCK_JSON_PRETTY));
	dock_json_put(next);
	if (!bytes)
		return false;
	return tam_fs_write_atomic(path, bytes, strlen(bytes), TAM_FS_KEEP_MODE,
		0600) >= 0;
}

/* ---------- panel ---------- */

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

	/* HERO: icon, title, status, percentage. */
	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon = atom_label_add(hero, battery_glyph());
	atom_style(icon, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	atom_widget *title = atom_label_add(hero_text, "Battery");
	atom_style(title, "title");
	DOCK_OWNED(char) *status = dock_case_copy(mode_label(), -1, true);
	atom_widget *status_l = atom_label_add(hero_text, status);
	atom_style(status_l, "muted");
	DOCK_OWNED(char) *pct = percentage >= 0 ?
		dock_format("%d%%", percentage) : dock_duplicate("—");
	atom_widget *pct_l = atom_label_add(hero, pct);
	atom_style(pct_l, "title");

	/* STATS: two columns, mirroring the stock panel. */
	atom_separator_add(col);
	atom_widget *stats = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(stats, 0);
	atom_box_spacing_set(stats, 20);
	atom_widget *left = atom_box_add(stats, ATOM_VERTICAL);
	atom_expand(left, 1, 0);
	atom_box_padding_set(left, 0);
	atom_box_spacing_set(left, 4);
	atom_widget *right = atom_box_add(stats, ATOM_VERTICAL);
	atom_expand(right, 1, 0);
	atom_box_padding_set(right, 0);
	atom_box_spacing_set(right, 4);
	bool flow_idle = battery_full() || threshold_active();
	atom_widget *l1 = atom_label_add(left, "Battery size");
	atom_style(l1, "muted");
	atom_label_add(left, size_wh[0] ? size_wh : "");
	atom_widget *l2 = atom_label_add(left, "Charge cycles");
	atom_style(l2, "muted");
	atom_label_add(left, cycles[0] ? cycles : "—");
	DOCK_OWNED(char) *rlabel = dock_duplicate(threshold_active() ? "Charge limit" :
		(discharging() ? "Time left" : "Time to full"));
	atom_widget *l3 = atom_label_add(right, rlabel);
	atom_style(l3, "muted");
	DOCK_OWNED(char) *rvalue = dock_duplicate(threshold_active() ?
		(threshold[0] ? threshold : "-") :
		(flow_idle ? "-" : (time_left[0] ? time_left : "—")));
	atom_label_add(right, rvalue);
	DOCK_OWNED(char) *slabel = dock_duplicate(threshold_active() ? "Battery state" :
		(discharging() ? "Discharging" : "Charging"));
	atom_widget *l4 = atom_label_add(right, slabel);
	atom_style(l4, "muted");
	DOCK_OWNED(char) *svalue = dock_duplicate(threshold_active() ? "Holding" :
		(battery_full() ? "-" : (rate[0] ? rate : "")));
	atom_label_add(right, svalue);

	/* POWER PROFILE picker. */
	atom_separator_add(col);
	atom_widget *prof_head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(prof_head, 0);
	atom_box_spacing_set(prof_head, 8);
	atom_widget *prof_title = atom_label_add(prof_head, "POWER PROFILE");
	atom_style(prof_title, "heading");
	atom_expand(prof_title, 1, 0);
	atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(row, 0);
	atom_box_spacing_set(row, 6);
	if (profile_count == 0) {
		atom_widget *empty = atom_label_add(col, "No power profiles");
		atom_style(empty, "muted");
	}
	for (size_t i = 0; i < profile_count; i++) {
		const char *name = profiles[i];
		DOCK_OWNED(char) *text = dock_format("%s %s",
			profile_glyph(name), name);
		atom_widget *btn = dock_button_add(row, text,
			profile_clicked, (void *)name);
		if (!btn)
			continue;
		if (!strcmp(name, active_profile))
			atom_style(btn, "active");
		atom_expand(btn, 1, 0);
		DOCK_OWNED(char) *tip = dock_format(
			"Use the %s power profile", name);
		atom_tooltip_set(btn, tip);
	}

	atom_widget *pct_btn = dock_button_add(col,
		show_percentage ? "Hide percentage" : "Show percentage",
		toggle_clicked, NULL);
	if (pct_btn)
		atom_tooltip_set(pct_btn, "Toggle the bar percentage readout");

	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.power v" POWER_VERSION);
	atom_style(ver, "muted");
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->poll_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->poll_timer);
	if (open_panel == view)
		open_panel = NULL;
	free(view);
}

bool power_panel(atom_widget *parent, void (*close_cb)(void))
{
	if (!parent) {
		if (open_panel)
			render_panel();
		return open_panel != NULL;
	}
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	struct panel_view *view = calloc(1, sizeof(struct panel_view));
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	if (offline)
		load_fixture();
	else {
		poll_battery();
		poll_profiles();
	}
	snap_cursor_to_active();
	render_panel();
	view->poll_timer = atom_loop_timer(atom_main_loop(), PANEL_POLL_MS,
		panel_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void power_refresh(void)
{
	if (offline)
		load_fixture();
	else {
		poll_battery();
		poll_profiles();
	}
	if (open_panel)
		render_panel();
}

void power_update(dock_json *settings, bool active)
{
	dock_json *show = dock_json_member(settings, "showPercentage");
	if (dock_json_is_type(show, DOCK_JSON_BOOL))
		show_percentage = dock_json_get_boolean(show);
	bool was = enabled;
	enabled = active;
	offline = dock_strcmp(getenv("TAMLINUX_POWER_OFFLINE"), "1") == 0;
	if (!enabled || offline)
		dock_profiles_unsubscribe(DOCK_PROFILE_POWER);
	else
		dock_profiles_subscribe(DOCK_PROFILE_POWER, profiles_changed);
	if (!enabled) {
		if (status_timer) {
			atom_loop_timer_cancel(atom_main_loop(), status_timer);
			status_timer = 0;
		}
		for (int i = 0; i <= JOB_LAST; i++)
			clear_job(i);
		return;
	}
	if (!was) {
		if (offline) {
			load_fixture();
		} else {
			poll_battery();
			poll_profiles();
			if (!status_timer && atom_main_loop())
				status_timer = atom_loop_timer(atom_main_loop(),
					STATUS_POLL_MS, status_tick, NULL);
		}
	}
}

void power_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = dock_strcmp(getenv("TAMLINUX_POWER_OFFLINE"), "1") == 0;
	spawn_count_env = dock_duplicate(getenv("TAMLINUX_POWER_SPAWN_COUNT"));
	show_percentage = false;
	present = false;
	state = POWER_UNKNOWN;
	percentage = -1;
	rate[0] = size_wh[0] = time_left[0] = cycles[0] = threshold[0] = '\0';
	clear_profiles();
	glyph_buf[0] = '\0';
	if (offline)
		load_fixture();
	else
		publish();
}

void power_stop(void)
{
	dock_profiles_unsubscribe(DOCK_PROFILE_POWER);
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	for (int i = 0; i <= JOB_LAST; i++)
		clear_job(i);
	clear_profiles();
	DOCK_CLEAR(&tooltip, free);
	DOCK_CLEAR(&spawn_count_env, free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	show_percentage = false;
	present = false;
	state = POWER_UNKNOWN;
	percentage = -1;
	glyph_buf[0] = '\0';
	rate[0] = size_wh[0] = time_left[0] = cycles[0] = threshold[0] = '\0';
}

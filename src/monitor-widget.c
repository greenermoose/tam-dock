/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "monitor-widget.h"
#include "dock-util.h"

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

enum {
	MON_MAX = 16,
	MON_MAX_PROFILES = 24,
	MON_OUTPUT_LIMIT = 262144,
	MON_TEXT_MIN = 9,
	MON_TEXT_MAX = 18
};

enum align_mode { ALIGN_BOTTOM = 0, ALIGN_CENTER = 1, ALIGN_TOP = 2 };

struct mon_display {
	char name[64];
	char description[160];
	char workspace[32];
	int width, height;
	double refresh_rate;
	int x, y;
	double scale;
	int transform;
	bool enabled;
	bool focused;
	bool dpms;
	bool vrr;
	bool brightness_avail;
	int brightness;
};

struct mon_profile {
	char id[64];
	char name[64];
};

struct mon_panel_view {
	atom_widget *root;
	atom_widget *content;
	void (*close_cb)(void);
	int preview_timer;
	int dpms_timer;
};

static struct mon_display live_mons[MON_MAX];
static size_t live_count;
static struct mon_display staged_mons[MON_MAX];
static size_t staged_count;
static bool has_staged;
static enum align_mode cur_align = ALIGN_BOTTOM;

static struct mon_profile profiles[MON_MAX_PROFILES];
static size_t profile_count;
static size_t selected_profile;
static bool confirm_delete;

static char preview_token[96];
static int preview_seconds;
static char dpms_safety_mon[64];
static int dpms_countdown;
static char status_msg[192];

static int text_size_px = 12;
static bool enabled;
static void (*changed_cb)(void);
static char *tooltip_text;
static struct mon_panel_view *open_panel;

static tam_exec_proc_t *state_job;
static tam_exec_proc_t *profiles_job;
static tam_exec_proc_t *layout_job;
static tam_exec_proc_t *action_job;
static tam_exec_proc_t *textsize_job;

static void render_panel(void);

/* ---------- helper discovery & closed env ---------- */

static char *find_monitor_helper(const char *name)
{
	char *p = dock_plugin_helper("fred.monitor", name);
	if (p)
		return p;
	static const char *const dirs[] = {
		"/usr/lib/tamlinux/current/share/tamlinux/plugins/fred.monitor",
		"../tamlinux/src/desktop/plugins/fred.monitor",
		"/home/fred/Code/tamlinux/tamlinux/src/desktop/plugins/fred.monitor",
		NULL
	};
	for (size_t i = 0; dirs[i]; i++) {
		g_autofree char *cand = g_build_filename(dirs[i], name, NULL);
		if (g_file_test(cand, G_FILE_TEST_IS_EXECUTABLE))
			return g_steal_pointer(&cand);
	}
	return NULL;
}

static const char *find_compositor_commands_dir(void)
{
	const char *env = g_getenv("TAMLINUX_COMPOSITOR_COMMANDS");
	if (env && *env && g_file_test(env, G_FILE_TEST_IS_DIR))
		return env;
	static const char *const dirs[] = {
		"/usr/lib/tamlinux/current/share/tamlinux/shell/host",
		"/home/fred/Code/tamlinux/tamlinux/src/desktop/shell/host",
		NULL
	};
	for (size_t i = 0; dirs[i]; i++)
		if (g_file_test(dirs[i], G_FILE_TEST_IS_DIR))
			return dirs[i];
	return "/usr/lib/tamlinux/current/share/tamlinux/shell/host";
}

static GPtrArray *build_env_argv(void)
{
	static const char *const keys[] = {
		"HOME", "LC_ALL", "LANG", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME",
		"XDG_STATE_HOME", "XDG_CACHE_HOME", "WAYLAND_DISPLAY",
		"TAM_PANE_SOCKET", "TAMLINUX_BIN", "TAMLINUX_PLUGINS_DIR", NULL
	};
	g_auto(GStrv) env = dock_closed_env(keys);
	GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, g_strdup(env[i]));
	g_ptr_array_add(argv, g_strdup_printf("TAMLINUX_COMPOSITOR_COMMANDS=%s",
		find_compositor_commands_dir()));
	g_ptr_array_add(argv, g_strdup("TAMLINUX_COMPOSITOR_LIVE_ACTIONS=1"));
	return argv;
}

/* ---------- sorting, alignment & staging ---------- */

static int cmp_mon_x(const void *a, const void *b)
{
	const struct mon_display *ma = a, *mb = b;
	if (ma->x != mb->x)
		return ma->x < mb->x ? -1 : 1;
	return strcmp(ma->name, mb->name);
}

static int logical_w(const struct mon_display *m)
{
	double sc = m->scale > 0.1 ? m->scale : 1.0;
	int w = (m->transform & 1) ? m->height : m->width;
	return (int)llround((double)w / sc);
}

static int logical_h(const struct mon_display *m)
{
	double sc = m->scale > 0.1 ? m->scale : 1.0;
	int h = (m->transform & 1) ? m->width : m->height;
	return (int)llround((double)h / sc);
}

static void recompute_positions(struct mon_display *mons, size_t n, enum align_mode align)
{
	int max_h = 0;
	for (size_t i = 0; i < n; i++) {
		if (!mons[i].enabled)
			continue;
		int lh = logical_h(&mons[i]);
		if (lh > max_h)
			max_h = lh;
	}
	int x = 0;
	for (size_t i = 0; i < n; i++) {
		if (!mons[i].enabled)
			continue;
		int lh = logical_h(&mons[i]);
		mons[i].x = x;
		if (align == ALIGN_TOP)
			mons[i].y = 0;
		else if (align == ALIGN_CENTER)
			mons[i].y = (max_h - lh) / 2;
		else
			mons[i].y = max_h - lh;
		x += logical_w(&mons[i]);
	}
}

static void ensure_staged(void)
{
	if (has_staged)
		return;
	memcpy(staged_mons, live_mons, sizeof(live_mons));
	staged_count = live_count;
	has_staged = true;
}

static struct mon_display *active_mons(size_t *out_n)
{
	if (has_staged) {
		*out_n = staged_count;
		return staged_mons;
	}
	*out_n = live_count;
	return live_mons;
}

static char *serialize_layout_json(const struct mon_display *mons, size_t n)
{
	json_object *arr = json_object_new_array();
	for (size_t i = 0; i < n; i++) {
		json_object *o = json_object_new_object();
		json_object_object_add(o, "name", json_object_new_string(mons[i].name));
		json_object_object_add(o, "enabled", json_object_new_boolean(mons[i].enabled));
		json_object_object_add(o, "width", json_object_new_int(mons[i].width));
		json_object_object_add(o, "height", json_object_new_int(mons[i].height));
		json_object_object_add(o, "refreshRate", json_object_new_double(mons[i].refresh_rate));
		json_object_object_add(o, "x", json_object_new_int(mons[i].x));
		json_object_object_add(o, "y", json_object_new_int(mons[i].y));
		json_object_object_add(o, "scale", json_object_new_double(mons[i].scale));
		json_object_object_add(o, "transform", json_object_new_int(mons[i].transform));
		json_object_array_add(arr, o);
	}
	const char *s = json_object_to_json_string_ext(arr, JSON_C_TO_STRING_PLAIN);
	char *out = g_strdup(s ? s : "[]");
	json_object_put(arr);
	return out;
}

/* ---------- parsing helpers ---------- */

static bool parse_state_json(const char *raw, size_t len)
{
	json_object *doc = dock_json_parse_strict(raw, len, json_type_object);
	if (!doc)
		return false;
	json_object *arr = dock_json_member(doc, "displays");
	if (!json_object_is_type(arr, json_type_array)) {
		json_object_put(doc);
		return false;
	}
	size_t n = json_object_array_length(arr);
	live_count = 0;
	for (size_t i = 0; i < n && live_count < MON_MAX; i++) {
		json_object *d = json_object_array_get_idx(arr, i);
		if (!json_object_is_type(d, json_type_object))
			continue;
		const char *name = dock_json_str(d, "name", "");
		if (!*name)
			continue;
		struct mon_display m;
		memset(&m, 0, sizeof(m));
		g_strlcpy(m.name, name, sizeof(m.name));
		g_strlcpy(m.description, dock_json_str(d, "description", name), sizeof(m.description));
		g_strlcpy(m.workspace, dock_json_str(d, "workspace", "1"), sizeof(m.workspace));
		m.width = (int)dock_json_num(d, "width", 1920);
		m.height = (int)dock_json_num(d, "height", 1080);
		m.refresh_rate = dock_json_num(d, "refreshRate", 60.0);
		m.x = (int)dock_json_num(d, "x", 0);
		m.y = (int)dock_json_num(d, "y", 0);
		m.scale = dock_json_num(d, "scale", 1.0);
		if (m.scale <= 0.1)
			m.scale = 1.0;
		m.transform = (int)dock_json_num(d, "transform", 0);
		m.enabled = json_object_get_boolean(dock_json_member(d, "enabled"));
		m.focused = json_object_get_boolean(dock_json_member(d, "focused"));
		m.dpms = json_object_get_boolean(dock_json_member(d, "dpmsStatus"));
		m.vrr = json_object_get_boolean(dock_json_member(d, "vrr"));
		m.brightness_avail = json_object_get_boolean(dock_json_member(d, "brightnessAvailable"));
		m.brightness = (int)dock_json_num(d, "brightness", 100);
		live_mons[live_count++] = m;
	}
	if (live_count > 1)
		qsort(live_mons, live_count, sizeof(live_mons[0]), cmp_mon_x);
	json_object_put(doc);

	GString *tip = g_string_new(NULL);
	for (size_t i = 0; i < live_count; i++) {
		if (tip->len)
			g_string_append_c(tip, '\n');
		g_string_append_printf(tip, "%s  %dx%d @%.0fHz  %.2gx%s",
			live_mons[i].name, live_mons[i].width, live_mons[i].height,
			live_mons[i].refresh_rate, live_mons[i].scale,
			live_mons[i].focused ? " *" : "");
	}
	if (!tip->len)
		g_string_append(tip, "No monitors detected");
	g_string_append_printf(tip, "\n\nfred.monitor v%s", MONITOR_VERSION);
	g_free(tooltip_text);
	tooltip_text = g_string_free(tip, false);
	if (changed_cb)
		changed_cb();
	return true;
}

static bool parse_profiles_json(const char *raw, size_t len)
{
	json_object *doc = dock_json_parse_strict(raw, len, json_type_object);
	if (!doc)
		return false;
	json_object *arr = dock_json_member(doc, "profiles");
	profile_count = 0;
	if (json_object_is_type(arr, json_type_array)) {
		size_t n = json_object_array_length(arr);
		for (size_t i = 0; i < n && profile_count < MON_MAX_PROFILES; i++) {
			json_object *p = json_object_array_get_idx(arr, i);
			const char *id = dock_json_str(p, "id", "");
			const char *name = dock_json_str(p, "name", id);
			if (!*id)
				continue;
			g_strlcpy(profiles[profile_count].id, id, sizeof(profiles[0].id));
			g_strlcpy(profiles[profile_count].name, name, sizeof(profiles[0].name));
			profile_count++;
		}
	}
	if (selected_profile >= profile_count)
		selected_profile = 0;
	json_object_put(doc);
	return true;
}

static int parse_text_size_output(const char *raw)
{
	if (!raw)
		return -1;
	const char *p = strstr(raw, "text size:");
	if (!p)
		return -1;
	int px = 0;
	if (sscanf(p, "text size: %d", &px) == 1 && px >= MON_TEXT_MIN && px <= MON_TEXT_MAX)
		return px;
	return -1;
}

/* ---------- async polls & actions ---------- */

static void state_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	g_clear_pointer(&state_job, tam_exec_finish);
	if (res && res->stdout_buf && res->stdout_len > 0)
		parse_state_json(res->stdout_buf, res->stdout_len);
	if (open_panel)
		render_panel();
}

static void poll_state(void)
{
	if (state_job)
		return;
	g_autofree char *helper = find_monitor_helper("fred-monitor-state");
	if (!helper)
		return;
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 8000, .max_output = MON_OUTPUT_LIMIT };
	state_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, state_done, NULL);
	g_ptr_array_unref(argv);
}

static void profiles_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	g_clear_pointer(&profiles_job, tam_exec_finish);
	if (res && res->stdout_buf && res->stdout_len > 0)
		parse_profiles_json(res->stdout_buf, res->stdout_len);
	if (open_panel)
		render_panel();
}

static void poll_profiles(void)
{
	if (profiles_job)
		return;
	g_autofree char *helper = find_monitor_helper("fred-monitor-layout");
	if (!helper)
		return;
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup("profile-list"));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 4000, .max_output = 65536 };
	profiles_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, profiles_done, NULL);
	g_ptr_array_unref(argv);
}

static void textsize_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	g_clear_pointer(&textsize_job, tam_exec_finish);
	if (res && res->stdout_buf) {
		int px = parse_text_size_output(res->stdout_buf);
		if (px > 0)
			text_size_px = px;
	}
	if (open_panel)
		render_panel();
}

static void poll_text_size(void)
{
	if (textsize_job)
		return;
	g_autofree char *helper = dock_tam_helper("tam-display-text-size");
	if (!helper)
		return;
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 3000, .max_output = 4096 };
	textsize_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, textsize_done, NULL);
	g_ptr_array_unref(argv);
}

static void set_text_size(int px)
{
	if (px < MON_TEXT_MIN) px = MON_TEXT_MIN;
	if (px > MON_TEXT_MAX) px = MON_TEXT_MAX;
	text_size_px = px;
	g_autofree char *helper = dock_tam_helper("tam-display-text-size");
	if (!helper)
		return;
	g_clear_pointer(&textsize_job, tam_exec_finish);
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup_printf("%d", px));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 4000, .max_output = 4096 };
	textsize_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, textsize_done, NULL);
	g_ptr_array_unref(argv);
	if (open_panel)
		render_panel();
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	g_clear_pointer(&action_job, tam_exec_finish);
	poll_state();
}

static void set_brightness(const char *mon_name, int pct)
{
	if (pct < 5) pct = 5;
	if (pct > 100) pct = 100;
	for (size_t i = 0; i < live_count; i++)
		if (!strcmp(live_mons[i].name, mon_name))
			live_mons[i].brightness = pct;
	for (size_t i = 0; i < staged_count; i++)
		if (!strcmp(staged_mons[i].name, mon_name))
			staged_mons[i].brightness = pct;
	g_autofree char *helper = find_monitor_helper("fred-monitor-state");
	if (!helper)
		return;
	g_clear_pointer(&action_job, tam_exec_finish);
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup("--set-brightness"));
	g_ptr_array_add(argv, g_strdup(mon_name));
	g_ptr_array_add(argv, g_strdup_printf("%d", pct));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 6000, .max_output = 4096 };
	action_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, action_done, NULL);
	g_ptr_array_unref(argv);
	if (open_panel)
		render_panel();
}

static void run_dpms(const char *mon_name, bool on)
{
	g_autofree char *pane = dock_tam_helper("tam-pane");
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(pane ? pane : "tam-pane"));
	g_ptr_array_add(argv, g_strdup("msg"));
	g_ptr_array_add(argv, g_strdup("output"));
	g_ptr_array_add(argv, g_strdup(mon_name));
	g_ptr_array_add(argv, g_strdup("dpms"));
	g_ptr_array_add(argv, g_strdup(on ? "on" : "off"));
	g_ptr_array_add(argv, NULL);
	g_clear_pointer(&action_job, tam_exec_finish);
	tam_exec_opts_t opts = { .timeout_ms = 4000, .max_output = 4096 };
	action_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, action_done, NULL);
	g_ptr_array_unref(argv);
}

static bool dpms_tick(void *unused)
{
	(void)unused;
	if (!open_panel || !dpms_safety_mon[0])
		return false;
	dpms_countdown--;
	if (dpms_countdown <= 0) {
		char mon[64];
		g_strlcpy(mon, dpms_safety_mon, sizeof(mon));
		dpms_safety_mon[0] = '\0';
		open_panel->dpms_timer = 0;
		run_dpms(mon, true);
		g_strlcpy(status_msg, "Restored monitor power automatically.", sizeof(status_msg));
		render_panel();
		return false;
	}
	render_panel();
	return true;
}

static void toggle_dpms_cb(atom_widget *btn, void *data)
{
	(void)btn;
	const char *name = data;
	if (!name || !*name)
		return;
	if (!strcmp(dpms_safety_mon, name)) {
		dpms_safety_mon[0] = '\0';
		if (open_panel && open_panel->dpms_timer) {
			atom_loop_timer_cancel(atom_main_loop(), open_panel->dpms_timer);
			open_panel->dpms_timer = 0;
		}
		run_dpms(name, true);
		g_strlcpy(status_msg, "Monitor power restored.", sizeof(status_msg));
		if (open_panel)
			render_panel();
		return;
	}
	bool cur_on = true;
	for (size_t i = 0; i < live_count; i++)
		if (!strcmp(live_mons[i].name, name))
			cur_on = live_mons[i].dpms;
	if (cur_on) {
		g_strlcpy(dpms_safety_mon, name, sizeof(dpms_safety_mon));
		dpms_countdown = 10;
		run_dpms(name, false);
		if (open_panel) {
			if (open_panel->dpms_timer)
				atom_loop_timer_cancel(atom_main_loop(), open_panel->dpms_timer);
			open_panel->dpms_timer = atom_loop_timer(atom_main_loop(), 1000, dpms_tick, NULL);
			render_panel();
		}
	} else {
		run_dpms(name, true);
	}
}

static void reset_mon_cb(atom_widget *btn, void *data)
{
	(void)btn;
	const char *name = data;
	g_autofree char *helper = find_monitor_helper("fred-monitor-reset");
	if (!helper || !name)
		return;
	snprintf(status_msg, sizeof(status_msg), "Retraining link on %s...", name);
	g_clear_pointer(&action_job, tam_exec_finish);
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup(name));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 25000, .max_output = 8192 };
	action_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, action_done, NULL);
	g_ptr_array_unref(argv);
	if (open_panel)
		render_panel();
}

/* ---------- layout preview / keep / revert / profiles ---------- */

static bool preview_tick(void *unused)
{
	(void)unused;
	if (!open_panel || !preview_token[0])
		return false;
	preview_seconds--;
	if (preview_seconds <= 0) {
		preview_token[0] = '\0';
		has_staged = false;
		open_panel->preview_timer = 0;
		g_strlcpy(status_msg, "Preview timed out; reverted to previous layout.", sizeof(status_msg));
		poll_state();
		render_panel();
		return false;
	}
	render_panel();
	return true;
}

static void layout_done(tam_exec_result_t *res, void *data)
{
	g_autofree char *op = data;
	g_clear_pointer(&layout_job, tam_exec_finish);
	if (res && res->stdout_buf && res->stdout_len > 0) {
		json_object *doc = dock_json_parse_strict(res->stdout_buf, res->stdout_len, json_type_object);
		if (doc) {
			bool ok = json_object_get_boolean(dock_json_member(doc, "ok"));
			if (!ok) {
				snprintf(status_msg, sizeof(status_msg), "%s",
					dock_json_str(doc, "error", "Layout action failed"));
			} else if (!g_strcmp0(op, "preview")) {
				g_strlcpy(preview_token, dock_json_str(doc, "token", ""), sizeof(preview_token));
				preview_seconds = (int)dock_json_num(doc, "seconds", 15);
				g_strlcpy(status_msg, "Preview active — confirm within 15 seconds.", sizeof(status_msg));
				if (open_panel) {
					if (open_panel->preview_timer)
						atom_loop_timer_cancel(atom_main_loop(), open_panel->preview_timer);
					open_panel->preview_timer = atom_loop_timer(atom_main_loop(), 1000, preview_tick, NULL);
				}
				poll_state();
			} else if (!g_strcmp0(op, "keep")) {
				preview_token[0] = '\0';
				has_staged = false;
				g_strlcpy(status_msg, "Layout saved.", sizeof(status_msg));
				poll_state();
			} else if (!g_strcmp0(op, "revert")) {
				preview_token[0] = '\0';
				has_staged = false;
				g_strlcpy(status_msg, "Layout reverted.", sizeof(status_msg));
				poll_state();
			} else if (!g_strcmp0(op, "profile-save")) {
				g_strlcpy(status_msg, "Saved layout profile.", sizeof(status_msg));
				poll_profiles();
			} else if (!g_strcmp0(op, "profile-delete")) {
				confirm_delete = false;
				g_strlcpy(status_msg, "Deleted saved layout.", sizeof(status_msg));
				poll_profiles();
			} else if (!g_strcmp0(op, "profile-load")) {
				json_object *lay = dock_json_member(doc, "layout");
				if (json_object_is_type(lay, json_type_array)) {
					ensure_staged();
					size_t ln = json_object_array_length(lay);
					for (size_t i = 0; i < ln; i++) {
						json_object *s = json_object_array_get_idx(lay, i);
						const char *nm = dock_json_str(s, "name", "");
						for (size_t j = 0; j < staged_count; j++) {
							if (strcmp(staged_mons[j].name, nm) != 0)
								continue;
							staged_mons[j].x = (int)dock_json_num(s, "x", staged_mons[j].x);
							staged_mons[j].y = (int)dock_json_num(s, "y", staged_mons[j].y);
							staged_mons[j].scale = dock_json_num(s, "scale", staged_mons[j].scale);
							staged_mons[j].transform = (int)dock_json_num(s, "transform", staged_mons[j].transform);
						}
					}
					if (staged_count > 1)
						qsort(staged_mons, staged_count, sizeof(staged_mons[0]), cmp_mon_x);
					g_strlcpy(status_msg, "Saved layout staged. Click Apply to preview.", sizeof(status_msg));
				}
			}
			json_object_put(doc);
		}
	}
	if (open_panel)
		render_panel();
}

static void run_layout_cmd(const char *action, const char *arg, const char *stdin_json)
{
	g_autofree char *helper = find_monitor_helper("fred-monitor-layout");
	if (!helper)
		return;
	g_clear_pointer(&layout_job, tam_exec_finish);
	GPtrArray *argv = build_env_argv();
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup(action));
	if (arg && *arg)
		g_ptr_array_add(argv, g_strdup(arg));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = {
		.timeout_ms = 8000,
		.max_output = 65536,
		.input = stdin_json,
		.input_len = stdin_json ? strlen(stdin_json) : 0
	};
	layout_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, layout_done, g_strdup(action));
	g_ptr_array_unref(argv);
}

static void apply_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	size_t n = 0;
	struct mon_display *mons = active_mons(&n);
	g_autofree char *json = serialize_layout_json(mons, n);
	run_layout_cmd("preview", NULL, json);
}

static void discard_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	has_staged = false;
	status_msg[0] = '\0';
	if (open_panel)
		render_panel();
}

static void keep_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	if (preview_token[0])
		run_layout_cmd("keep", preview_token, NULL);
}

static void revert_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	if (preview_token[0])
		run_layout_cmd("revert", preview_token, NULL);
}

static void profile_selected_cb(atom_widget *dd, void *d)
{
	(void)d;
	size_t idx = atom_dropdown_selected_get(dd);
	if (idx < profile_count)
		selected_profile = idx;
	confirm_delete = false;
}

static void restore_profile_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	if (selected_profile < profile_count)
		run_layout_cmd("profile-load", profiles[selected_profile].id, NULL);
}

static void save_profile_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	const char *name = (selected_profile < profile_count)
		? profiles[selected_profile].name : "Default";
	size_t n = 0;
	struct mon_display *mons = active_mons(&n);
	g_autofree char *json = serialize_layout_json(mons, n);
	run_layout_cmd("profile-save", name, json);
}

static void delete_profile_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	if (selected_profile >= profile_count)
		return;
	if (!confirm_delete) {
		confirm_delete = true;
		g_strlcpy(status_msg, "Click Delete again to remove this saved layout.", sizeof(status_msg));
		if (open_panel)
			render_panel();
		return;
	}
	run_layout_cmd("profile-delete", profiles[selected_profile].id, NULL);
}

static void align_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	cur_align = (enum align_mode)((cur_align + 1) % 3);
	ensure_staged();
	recompute_positions(staged_mons, staged_count, cur_align);
	if (open_panel)
		render_panel();
}

static void identify_cb(atom_widget *b, void *d)
{
	(void)b; (void)d;
	size_t n = 0;
	struct mon_display *mons = active_mons(&n);
	GString *msg = g_string_new("Displays: ");
	for (size_t i = 0; i < n; i++) {
		const char *pos = (n == 1) ? "Single" : (i == 0 ? "Left" : (i + 1 == n ? "Right" : "Center"));
		if (i)
			g_string_append(msg, "  |  ");
		g_string_append_printf(msg, "%s = %s", pos, mons[i].name);
	}
	g_strlcpy(status_msg, msg->str, sizeof(status_msg));
	g_autofree char *notif = dock_tam_helper("tam-notification-send");
	if (notif) {
		const char *argv[] = { notif, "Display Identify", msg->str, NULL };
		(void)tam_spawn_detached(argv);
	}
	g_string_free(msg, true);
	if (open_panel)
		render_panel();
}

static void move_left_cb(atom_widget *b, void *data)
{
	(void)b;
	size_t idx = GPOINTER_TO_UINT(data);
	ensure_staged();
	if (idx == 0 || idx >= staged_count)
		return;
	struct mon_display tmp = staged_mons[idx - 1];
	staged_mons[idx - 1] = staged_mons[idx];
	staged_mons[idx] = tmp;
	recompute_positions(staged_mons, staged_count, cur_align);
	if (open_panel)
		render_panel();
}

static void move_right_cb(atom_widget *b, void *data)
{
	(void)b;
	size_t idx = GPOINTER_TO_UINT(data);
	ensure_staged();
	if (idx + 1 >= staged_count)
		return;
	struct mon_display tmp = staged_mons[idx + 1];
	staged_mons[idx + 1] = staged_mons[idx];
	staged_mons[idx] = tmp;
	recompute_positions(staged_mons, staged_count, cur_align);
	if (open_panel)
		render_panel();
}

/* ---------- interactive slider canvas ---------- */

enum slider_kind { SLIDER_SCALE = 0, SLIDER_BRIGHTNESS = 1, SLIDER_TEXT = 2 };

struct slider_ctx {
	enum slider_kind kind;
	size_t mon_index;
	double min_val, max_val, value;
	bool dragging;
};

static void slider_free(atom_widget *w, void *data)
{
	(void)w;
	g_free(data);
}

static void slider_draw(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct slider_ctx *ctx = data;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_draw_fill(s, area, bg);

	int pad = atom_widget_px(canvas, 8);
	int track_h = atom_widget_px(canvas, 4);
	if (track_h < 3) track_h = 3;
	int knob = atom_widget_px(canvas, 14);
	int x0 = area.x + pad;
	int tw = area.w - 2 * pad;
	if (tw < 10)
		return;
	int cy = area.y + area.h / 2;
	double frac = (ctx->max_val > ctx->min_val)
		? (ctx->value - ctx->min_val) / (ctx->max_val - ctx->min_val) : 0.0;
	if (frac < 0.0) frac = 0.0;
	if (frac > 1.0) frac = 1.0;
	int kx = x0 + (int)lround(frac * tw);

	struct atom_rect track = { x0, cy - track_h / 2, tw, track_h };
	atom_draw_rrect(s, track, track_h / 2, (0x38u << 24) | (fg & 0x00ffffffu));
	if (kx > x0) {
		struct atom_rect fill = { x0, cy - track_h / 2, kx - x0, track_h };
		atom_draw_rrect(s, fill, track_h / 2, accent);
	}
	struct atom_rect kr = { kx - knob / 2, cy - knob / 2, knob, knob };
	atom_draw_rrect(s, kr, knob / 2, accent);
}

static void slider_apply(struct slider_ctx *ctx, double frac, bool commit)
{
	if (frac < 0.0) frac = 0.0;
	if (frac > 1.0) frac = 1.0;
	double v = ctx->min_val + frac * (ctx->max_val - ctx->min_val);
	if (ctx->kind == SLIDER_SCALE) {
		v = round(v * 4.0) / 4.0; /* 0.25x steps */
		ctx->value = v;
		if (commit) {
			ensure_staged();
			if (ctx->mon_index < staged_count) {
				staged_mons[ctx->mon_index].scale = v;
				recompute_positions(staged_mons, staged_count, cur_align);
				if (open_panel)
					render_panel();
			}
		}
	} else if (ctx->kind == SLIDER_BRIGHTNESS) {
		int pct = (int)llround(v / 5.0) * 5;
		if (pct < 5) pct = 5;
		if (pct > 100) pct = 100;
		ctx->value = (double)pct;
		if (commit) {
			size_t n = 0;
			struct mon_display *mons = active_mons(&n);
			if (ctx->mon_index < n)
				set_brightness(mons[ctx->mon_index].name, pct);
		}
	} else if (ctx->kind == SLIDER_TEXT) {
		int px = (int)llround(v);
		ctx->value = (double)px;
		if (commit)
			set_text_size(px);
	}
}

static bool slider_input(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	struct slider_ctx *ctx = data;
	int pad = atom_widget_px(canvas, 8);
	int w = atom_widget_px(canvas, 260);
	/* Use canvas width if wider */
	if (in->x > w)
		w = in->x + pad;
	if (in->type == ATOM_CANVAS_PRESS) {
		ctx->dragging = true;
		double frac = (double)(in->x - pad) / (double)(w > 2 * pad ? w - 2 * pad : 1);
		slider_apply(ctx, frac, true);
		return true;
	}
	if (in->type == ATOM_CANVAS_RELEASE) {
		ctx->dragging = false;
		return true;
	}
	return false;
}

static atom_widget *add_slider(atom_widget *parent, enum slider_kind kind,
	size_t mon_index, double min_v, double max_v, double cur_v, int min_w)
{
	struct slider_ctx *ctx = g_new0(struct slider_ctx, 1);
	ctx->kind = kind;
	ctx->mon_index = mon_index;
	ctx->min_val = min_v;
	ctx->max_val = max_v;
	ctx->value = cur_v;
	atom_widget *c = atom_canvas_add(parent, slider_draw, ctx);
	if (!c) {
		g_free(ctx);
		return NULL;
	}
	atom_min_size(c, min_w, 22);
	atom_expand(c, 1, 0);
	atom_canvas_input_set(c, slider_input, ctx);
	atom_canvas_cursor_set(c, ATOM_CANVAS_CURSOR_POINTER);
	atom_on(c, ATOM_DESTROY, slider_free, ctx);
	return c;
}

/* ---------- panel rendering ---------- */

static const char *align_label(enum align_mode m)
{
	if (m == ALIGN_TOP) return "Align: Top";
	if (m == ALIGN_CENTER) return "Align: Center";
	return "Align: Bottom";
}

static const char *count_title(size_t n)
{
	if (n == 0) return "Display: No Monitors";
	if (n == 1) return "Display: One Monitor";
	if (n == 2) return "Display: Two Monitors";
	if (n == 3) return "Display: Three Monitors";
	return "Display: Monitors";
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
	atom_box_padding_set(open_panel->content, 4);
	atom_box_spacing_set(open_panel->content, 10);

	size_t n = 0;
	struct mon_display *mons = active_mons(&n);

	/* Header row */
	atom_widget *hdr = atom_box_add(open_panel->content, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 10);
	g_autofree char *tstr = g_strdup_printf("%s  %s", MONITOR_GLYPH, count_title(n));
	atom_widget *title = atom_label_add(hdr, tstr);
	atom_style(title, "title");
	atom_widget *id_btn = atom_button_add(hdr, "Identify");
	if (id_btn)
		atom_on(id_btn, ATOM_CLICKED, identify_cb, NULL);
	atom_widget *al_btn = atom_button_add(hdr, align_label(cur_align));
	if (al_btn)
		atom_on(al_btn, ATOM_CLICKED, align_cb, NULL);
	atom_widget *spacer = atom_label_add(hdr, "");
	atom_expand(spacer, 1, 0);
	atom_widget *esc = atom_label_add(hdr, "Esc to close");
	atom_style(esc, "small");

	/* Saved Layouts bar */
	atom_widget *sl_hdr = atom_label_add(open_panel->content, "SAVED LAYOUTS");
	atom_style(sl_hdr, "small");
	atom_widget *sl_row = atom_box_add(open_panel->content, ATOM_HORIZONTAL);
	atom_box_padding_set(sl_row, 0);
	atom_box_spacing_set(sl_row, 8);
	const char *labels[MON_MAX_PROFILES + 1];
	size_t lcount = 0;
	if (profile_count == 0) {
		labels[lcount++] = "No saved layouts yet";
	} else {
		for (size_t i = 0; i < profile_count; i++)
			labels[lcount++] = profiles[i].name;
	}
	atom_widget *dd = atom_dropdown_add(sl_row, labels, lcount);
	if (dd) {
		atom_min_size(dd, 180, 0);
		if (selected_profile < lcount)
			atom_dropdown_selected_set(dd, selected_profile);
		atom_on(dd, ATOM_SELECTED, profile_selected_cb, NULL);
	}
	atom_widget *res_btn = atom_button_add(sl_row, "Restore");
	if (res_btn)
		atom_on(res_btn, ATOM_CLICKED, restore_profile_cb, NULL);
	atom_widget *sav_btn = atom_button_add(sl_row, "Save current");
	if (sav_btn)
		atom_on(sav_btn, ATOM_CLICKED, save_profile_cb, NULL);
	atom_widget *del_btn = atom_button_add(sl_row, confirm_delete ? "Confirm Delete" : "Delete");
	if (del_btn) {
		if (confirm_delete)
			atom_style(del_btn, "danger");
		atom_on(del_btn, ATOM_CLICKED, delete_profile_cb, NULL);
	}

	atom_widget *sl_note = atom_label_add(open_panel->content,
		"Restore only stages a saved arrangement. Apply previews it with the 15-second safety timer.");
	atom_style(sl_note, "small");

	/* Pending preview or staged changes bar */
	if (preview_token[0]) {
		atom_widget *pbar = atom_box_add(open_panel->content, ATOM_HORIZONTAL);
		atom_style(pbar, "card");
		atom_box_spacing_set(pbar, 10);
		g_autofree char *pm = g_strdup_printf("Keep this layout? Reverting in %ds...", preview_seconds);
		atom_widget *pl = atom_label_add(pbar, pm);
		atom_expand(pl, 1, 0);
		atom_widget *kb = atom_button_add(pbar, "Keep changes");
		if (kb) {
			atom_style(kb, "accent");
			atom_on(kb, ATOM_CLICKED, keep_cb, NULL);
		}
		atom_widget *rb = atom_button_add(pbar, "Revert now");
		if (rb) {
			atom_style(rb, "danger");
			atom_on(rb, ATOM_CLICKED, revert_cb, NULL);
		}
	} else if (has_staged) {
		atom_widget *sbar = atom_box_add(open_panel->content, ATOM_HORIZONTAL);
		atom_style(sbar, "card");
		atom_box_spacing_set(sbar, 10);
		atom_widget *sl = atom_label_add(sbar, "Staged layout changes ready.");
		atom_expand(sl, 1, 0);
		atom_widget *ab = atom_button_add(sbar, "Apply (15s preview)");
		if (ab) {
			atom_style(ab, "accent");
			atom_on(ab, ATOM_CLICKED, apply_cb, NULL);
		}
		atom_widget *db = atom_button_add(sbar, "Discard");
		if (db)
			atom_on(db, ATOM_CLICKED, discard_cb, NULL);
	}

	if (dpms_safety_mon[0]) {
		g_autofree char *dm = g_strdup_printf("%s powered off — restoring in %ds (click DPMS to restore now).",
			dpms_safety_mon, dpms_countdown);
		atom_widget *dl = atom_label_add(open_panel->content, dm);
		atom_style(dl, "accent");
	}
	if (status_msg[0]) {
		atom_widget *ml = atom_label_add(open_panel->content, status_msg);
		atom_style(ml, "small");
	}

	/* Side-by-side Monitor Cards */
	atom_widget *cards = atom_box_add(open_panel->content, ATOM_HORIZONTAL);
	atom_box_padding_set(cards, 0);
	atom_box_spacing_set(cards, 10);
	for (size_t i = 0; i < n; i++) {
		const struct mon_display *m = &mons[i];
		atom_widget *card = atom_box_add(cards, ATOM_VERTICAL);
		atom_style(card, "card");
		atom_expand(card, 1, 0);
		atom_box_spacing_set(card, 6);
		atom_min_size(card, 320, 0);

		/* Card header */
		atom_widget *ch = atom_box_add(card, ATOM_HORIZONTAL);
		atom_box_padding_set(ch, 0);
		atom_box_spacing_set(ch, 6);
		g_autofree char *cn = g_strdup_printf("%s %s", MONITOR_GLYPH, m->name);
		atom_widget *nl = atom_label_add(ch, cn);
		atom_style(nl, m->focused ? "heading" : "title");
		atom_widget *dl = atom_label_add(ch, m->description);
		atom_style(dl, "small");
		atom_expand(dl, 1, 0);

		const char *pos = (n == 1) ? "" : (i == 0 ? "Left" : (i + 1 == n ? "Right" : "Center"));
		if (*pos) {
			atom_widget *pl = atom_label_add(ch, pos);
			atom_style(pl, "small");
		}
		if (n > 1) {
			atom_widget *lb = atom_button_add(ch, "\xe2\x86\x90");
			if (lb) {
				atom_on(lb, ATOM_CLICKED, move_left_cb, GUINT_TO_POINTER((guint)i));
				if (i == 0)
					atom_disabled_set(lb, true);
			}
			atom_widget *rb = atom_button_add(ch, "\xe2\x86\x92");
			if (rb) {
				atom_on(rb, ATOM_CLICKED, move_right_cb, GUINT_TO_POINTER((guint)i));
				if (i + 1 == n)
					atom_disabled_set(rb, true);
			}
		}
		if (m->focused) {
			atom_widget *fb = atom_label_add(ch, "focused");
			atom_style(fb, "badge");
		}
		atom_widget *rst = atom_button_add(ch, "Reset");
		if (rst)
			atom_on(rst, ATOM_CLICKED, reset_mon_cb, (void *)m->name);

		/* Info line */
		g_autofree char *info = g_strdup_printf("VRR %s \xc2\xb7 workspace %s \xc2\xb7 %dx%d @%.0fHz",
			m->vrr ? "on" : "off", m->workspace, m->width, m->height, m->refresh_rate);
		atom_widget *il = atom_label_add(card, info);
		atom_style(il, "small");

		/* Scale */
		atom_widget *sc_hdr = atom_box_add(card, ATOM_HORIZONTAL);
		atom_box_padding_set(sc_hdr, 0);
		atom_widget *sc_l = atom_label_add(sc_hdr, "SCALE");
		atom_style(sc_l, "small");
		atom_expand(sc_l, 1, 0);
		g_autofree char *sc_v = g_strdup_printf("%.2g\xc3\x97", m->scale);
		atom_widget *sc_vl = atom_label_add(sc_hdr, sc_v);
		atom_style(sc_vl, "small");
		atom_widget *sc_cap = atom_label_add(card,
			"Sizes everything on this display and changes its usable workspace.");
		atom_style(sc_cap, "small");
		add_slider(card, SLIDER_SCALE, i, 0.75, 2.5, m->scale, 280);

		/* Brightness */
		if (m->brightness_avail) {
			atom_widget *br_hdr = atom_box_add(card, ATOM_HORIZONTAL);
			atom_box_padding_set(br_hdr, 0);
			atom_widget *br_l = atom_label_add(br_hdr, "BRIGHTNESS");
			atom_style(br_l, "small");
			atom_expand(br_l, 1, 0);
			g_autofree char *br_v = g_strdup_printf("%d%%", m->brightness);
			atom_widget *br_vl = atom_label_add(br_hdr, br_v);
			atom_style(br_vl, "small");
			add_slider(card, SLIDER_BRIGHTNESS, i, 5.0, 100.0, (double)m->brightness, 280);
		}

		/* DPMS */
		atom_widget *dp_row = atom_box_add(card, ATOM_HORIZONTAL);
		atom_box_padding_set(dp_row, 0);
		atom_widget *dp_l = atom_label_add(dp_row, "DPMS");
		atom_style(dp_l, "small");
		atom_expand(dp_l, 1, 0);
		atom_widget *dp_b = atom_button_add(dp_row, m->dpms ? "On" : "Off");
		if (dp_b) {
			atom_style(dp_b, m->dpms ? "accent" : "flat");
			atom_on(dp_b, ATOM_CLICKED, toggle_dpms_cb, (void *)m->name);
		}
	}

	/* Global Settings card */
	atom_widget *gcard = atom_box_add(open_panel->content, ATOM_VERTICAL);
	atom_style(gcard, "card");
	atom_box_spacing_set(gcard, 4);
	atom_widget *gh = atom_box_add(gcard, ATOM_HORIZONTAL);
	atom_box_padding_set(gh, 0);
	atom_widget *gl = atom_label_add(gh, "GLOBAL SETTINGS \xc2\xb7 ALL MONITORS");
	atom_style(gl, "small");
	atom_expand(gl, 1, 0);
	g_autofree char *tsv = g_strdup_printf("%dpx", text_size_px);
	atom_widget *tsl = atom_label_add(gh, tsv);
	atom_style(tsl, "small");
	atom_widget *gcap = atom_label_add(gcard,
		"Text Size changes fonts in the Tamlinux shell, GTK apps, and terminals everywhere. Per-monitor Scale changes the size of all content on that display and its usable workspace.");
	atom_style(gcap, "small");
	add_slider(gcard, SLIDER_TEXT, 0, MON_TEXT_MIN, MON_TEXT_MAX, (double)text_size_px, 400);

	/* Footer */
	atom_widget *ver = atom_label_add(open_panel->content, "fred.monitor v" MONITOR_VERSION);
	atom_style(ver, "small");
}

static void panel_destroyed(atom_widget *w, void *data)
{
	(void)w;
	struct mon_panel_view *v = data;
	if (v->preview_timer)
		atom_loop_timer_cancel(atom_main_loop(), v->preview_timer);
	if (v->dpms_timer)
		atom_loop_timer_cancel(atom_main_loop(), v->dpms_timer);
	if (open_panel == v)
		open_panel = NULL;
	g_free(v);
}

/* ---------- public API ---------- */

void monitor_start(void (*changed)(void))
{
	changed_cb = changed;
}

void monitor_stop(void)
{
	g_clear_pointer(&state_job, tam_exec_finish);
	g_clear_pointer(&profiles_job, tam_exec_finish);
	g_clear_pointer(&layout_job, tam_exec_finish);
	g_clear_pointer(&action_job, tam_exec_finish);
	g_clear_pointer(&textsize_job, tam_exec_finish);
	g_clear_pointer(&tooltip_text, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
}

void monitor_update(json_object *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	if (enabled && !was) {
		poll_state();
		poll_profiles();
		poll_text_size();
	}
}

const char *monitor_label(void)
{
	return MONITOR_GLYPH;
}

const char *monitor_tooltip(void)
{
	return tooltip_text ? tooltip_text : "Display\n\nfred.monitor v" MONITOR_VERSION;
}

void monitor_refresh(void)
{
	poll_state();
	poll_profiles();
	poll_text_size();
}

bool monitor_panel(atom_widget *parent, void (*close_cb)(void))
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
	struct mon_panel_view *view = g_new0(struct mon_panel_view, 1);
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		g_free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	confirm_delete = false;
	poll_state();
	poll_profiles();
	poll_text_size();
	render_panel();
	return true;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "display-widget.h"
#include "dock-util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

#define DISPLAY_VERSION "0.3.7"
#define STATUS_POLL_MS 5000
#define PANEL_POLL_MS 2000
#define OUTPUT_LIMIT 1048576
#define OUTPUT_MAX 24

enum job_kind {
	JOB_NONE = 0,
	JOB_MONITORS,
	JOB_GAMMA,
	JOB_NIGHT,
	JOB_BRIGHT,
	JOB_ACTION,
	JOB_LAST = JOB_ACTION
};

struct display_output {
	char name[128];
	char description[256];
	int w;
	int h;
	int phys_w;
	int phys_h;
	int refresh;
	double scale;
	bool focused;
	bool dpms;
	bool enabled;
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
static char *tooltip;
static GPtrArray *outputs;
static unsigned gamma_temp;
static bool night_enabled;
static unsigned night_temp;
static bool bright_supported;
static int bright_percent;
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_LAST + 1];
static int status_timer;
static char *spawn_count_env;

/* ---------- pure helpers (unit-tested) ---------- */

/* One tab-separated field value, or NULL. The pointer refers into the
 * fields array and stays valid while it lives. */
static const char *field_in(char **fields, const char *key)
{
	size_t keylen = strlen(key);
	for (size_t i = 0; fields[i]; i++) {
		if (!strncmp(fields[i], key, keylen) && fields[i][keylen] == '=')
			return fields[i] + keylen + 1;
	}
	return NULL;
}

static bool parse_ll(const char *text, long long *out)
{
	char *end = NULL;
	long long value = g_ascii_strtoll(text ? text : "", &end, 10);
	if (!text || !*text || !end || *end != '\0')
		return false;
	*out = value;
	return true;
}

static bool parse_double(const char *text, double *out)
{
	char *end = NULL;
	double value = g_ascii_strtod(text ? text : "", &end);
	if (!text || !*text || !end || *end != '\0')
		return false;
	*out = value;
	return true;
}

static void clear_outputs(void)
{
	if (outputs)
		g_ptr_array_set_size(outputs, 0);
}

/* Parses `tam-pane msg monitors` output. Lines the compositor wraps as
 * OK/END pass through untouched; only monitor rows land in the list. */
static void parse_monitors(const char *raw)
{
	clear_outputs();
	if (!outputs)
		outputs = g_ptr_array_new_with_free_func(g_free);
	if (!raw || !*raw)
		return;
	g_auto(GStrv) lines = g_strsplit(raw, "\n", -1);
	for (size_t i = 0; lines[i] && outputs->len < OUTPUT_MAX; i++) {
		if (!*lines[i] || !strcmp(lines[i], "OK") || !strcmp(lines[i], "END"))
			continue;
		/* Values may carry backslash escapes; names cannot hold
		 * tabs or newlines after this. */
		g_autofree char *line = g_strcompress(lines[i]);
		if (strncmp(line, "monitor", 7) != 0 ||
		    (line[7] != '\t' && line[7] != '\0'))
			continue;
		g_auto(GStrv) fields = g_strsplit(line, "\t", -1);
		struct display_output *out = g_new0(struct display_output, 1);
		const char *name = field_in(fields, "name");
		g_strlcpy(out->name, name ? name : "", sizeof(out->name));
		if (!out->name[0]) {
			g_free(out);
			continue;
		}
		const char *desc = field_in(fields, "description");
		g_strlcpy(out->description, desc ? desc : "", sizeof(out->description));
		long long v = 0;
		double d = 0.0;
		if (parse_ll(field_in(fields, "w"), &v) && v > 0 && v <= 32767)
			out->w = (int)v;
		if (parse_ll(field_in(fields, "h"), &v) && v > 0 && v <= 32767)
			out->h = (int)v;
		if (parse_ll(field_in(fields, "phys_w"), &v) && v >= 0)
			out->phys_w = (int)v;
		if (parse_ll(field_in(fields, "phys_h"), &v) && v >= 0)
			out->phys_h = (int)v;
		if (parse_ll(field_in(fields, "refresh"), &v) && v >= 0)
			out->refresh = (int)v;
		if (parse_double(field_in(fields, "scale"), &d) && d > 0.0 && d <= 8.0)
			out->scale = d;
		else
			out->scale = 1.0;
		if (parse_ll(field_in(fields, "focused"), &v))
			out->focused = v != 0;
		/* dpms defaults to on: only an explicit 0 means off. */
		out->dpms = !parse_ll(field_in(fields, "dpms"), &v) || v != 0;
		/* enabled defaults to on the same way. */
		out->enabled = !parse_ll(field_in(fields, "enabled"), &v) || v != 0;
		g_ptr_array_add(outputs, out);
	}
}

/* Parses `tam-pane msg gamma` output. Returns false on garbage. */
static bool parse_gamma(const char *raw, unsigned *temp, bool *on)
{
	if (!raw)
		return false;
	g_auto(GStrv) lines = g_strsplit(raw, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i] || !strcmp(lines[i], "OK") || !strcmp(lines[i], "END"))
			continue;
		g_autofree char *line = g_strdup(lines[i]);
		if (strncmp(line, "gamma", 5) != 0 ||
		    (line[5] != '\t' && line[5] != '\0'))
			return false;
		g_auto(GStrv) fields = g_strsplit(line, "\t", -1);
		long long v = 0;
		if (!parse_ll(field_in(fields, "temperature"), &v) || v <= 0)
			return false;
		*temp = (unsigned)v;
		if (!parse_ll(field_in(fields, "enabled"), &v))
			return false;
		*on = v != 0;
		return true;
	}
	return false;
}

/* Parses `tam-toggle-nightlight --status` JSON. Returns false on garbage. */
static bool parse_nightlight(const char *raw, bool *on, unsigned *temp)
{
	json_object *doc = dock_json_parse_strict(raw ? raw : "", raw ? strlen(raw) : 0,
		json_type_object);
	if (!doc)
		return false;
	json_object *flag = dock_json_member(doc, "enabled");
	bool value = false;
	if (json_object_is_type(flag, json_type_boolean))
		value = json_object_get_boolean(flag);
	else if (json_object_is_type(flag, json_type_int))
		value = json_object_get_int(flag) != 0;
	else {
		json_object_put(doc);
		return false;
	}
	long long v = (long long)dock_json_num(doc, "temperature", -1.0);
	json_object_put(doc);
	if (v <= 0)
		return false;
	*on = value;
	*temp = (unsigned)v;
	return true;
}

/* Parses `brightnessctl -m` machine output. Sets *supported when a
 * backlight-class device exists and *percent to its level. */
static void parse_brightness(const char *raw, bool *supported, int *percent,
	char *device, size_t devlen)
{
	*supported = false;
	*percent = -1;
	if (device && devlen > 0)
		device[0] = '\0';
	if (!raw || !*raw)
		return;
	g_auto(GStrv) lines = g_strsplit(raw, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		g_auto(GStrv) parts = g_strsplit(lines[i], ",", 5);
		if (!parts[0] || !parts[1] || !parts[2] || !parts[3] || !parts[4])
			continue;
		if (strcmp(g_strstrip(parts[1]), "backlight") != 0)
			continue;
		g_auto(GStrv) pct = g_strsplit(g_strstrip(parts[3]), "%", 2);
		long long v = 0;
		if (!parse_ll(pct[0], &v) || v < 0 || v > 100)
			continue;
		if (!*supported) {
			*supported = true;
			*percent = (int)v;
			if (device && devlen > 0)
				g_strlcpy(device, g_strstrip(parts[0]), devlen);
		}
	}
}

/* ---------- publish ---------- */

static char *describe_output(const struct display_output *out)
{
	if (out->w > 0 && out->h > 0) {
		if (out->refresh > 0) {
			int hz = (out->refresh + 500) / 1000;
			return g_strdup_printf("%s %dx%d @%dHz%s", out->name,
				out->w, out->h, hz, out->focused ? " *" : "");
		}
		return g_strdup_printf("%s %dx%d%s", out->name,
			out->w, out->h, out->focused ? " *" : "");
	}
	return g_strdup_printf("%s%s", out->name, out->focused ? " *" : "");
}

static char *build_tooltip(void)
{
	GString *tip = g_string_new(NULL);
	if (outputs) {
		for (guint i = 0; i < outputs->len; i++) {
			struct display_output *out = g_ptr_array_index(outputs, i);
			g_autofree char *line = describe_output(out);
			g_string_append_printf(tip, "%s%s%s\n", line,
				out->dpms ? "" : " (off)",
				!out->enabled ? " (disabled)" : "");
		}
	}
	if (!outputs || outputs->len == 0)
		g_string_append(tip, "No outputs\n");
	if (bright_supported && bright_percent >= 0)
		g_string_append_printf(tip, "Brightness %d%%\n", bright_percent);
	else
		g_string_append(tip, "Brightness unsupported\n");
	g_string_append_printf(tip, "Night light %s · %uK\n\ntamlinux.display v%s",
		night_enabled ? "on" : "off", night_temp, DISPLAY_VERSION);
	return g_string_free(tip, false);
}

static void publish(void)
{
	g_free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

/* ---------- closed-env spawn ---------- */

static char **closed_env_argv(void)
{
	static const char *const keys[] = {
		"HOME", "LC_ALL", "LANG", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY",
		"TAM_PANE_SOCKET", "DBUS_SESSION_BUS_ADDRESS", NULL
	};
	return dock_closed_env(keys);
}

static void bump_spawn(void)
{
	if (!spawn_count_env)
		return;
	const char *cur = g_getenv(spawn_count_env);
	int n = cur ? atoi(cur) : 0;
	g_autofree char *next = g_strdup_printf("%d", n + 1);
	g_setenv(spawn_count_env, next, true);
}

static void clear_job(enum job_kind kind)
{
	g_clear_pointer(&jobs[kind], tam_exec_finish);
}

static void render_panel(void);

/* Closed-env poll, mirroring the audio widget. Falls back to the bare
 * command name when no absolute helper path resolves: the closed PATH
 * still carries /usr/bin for packaged helpers. */
static bool start_helper(enum job_kind kind, const char *command,
	const char *const extra[], tam_exec_done_fn done, void *data,
	int timeout_ms)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	g_autofree char *resolved = g_find_program_in_path(command);
	g_auto(GStrv) env = closed_env_argv();
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, resolved ? resolved : (char *)command);
	if (extra) {
		for (size_t i = 0; extra[i]; i++)
			g_ptr_array_add(argv, (char *)extra[i]);
	}
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = {
		.timeout_ms = timeout_ms,
		.max_output = OUTPUT_LIMIT
	};
	jobs[kind] = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, done, data);
	g_ptr_array_free(argv, true);
	return jobs[kind] != NULL;
}

/* tam-pane speaks over its socket, so it runs with the ambient
 * environment exactly like the keyboard widget's polls. */
static bool start_pane(enum job_kind kind, const char *verb,
	tam_exec_done_fn done, int timeout_ms)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	const char *argv[] = { "tam-pane", "msg", verb, NULL };
	tam_exec_opts_t opts = {
		.timeout_ms = timeout_ms,
		.max_output = OUTPUT_LIMIT
	};
	jobs[kind] = tam_exec_start(atom_main_loop(), argv, &opts, done, NULL);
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

static void monitors_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_MONITORS);
	const char *text = response_text(res);
	if (!text)
		return;
	g_autofree char *raw = g_strndup(text, res->stdout_len);
	parse_monitors(raw);
	publish();
	if (open_panel)
		render_panel();
}

static void gamma_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_GAMMA);
	const char *text = response_text(res);
	if (!text)
		return;
	g_autofree char *raw = g_strndup(text, res->stdout_len);
	unsigned temp = 0;
	bool on = false;
	if (parse_gamma(raw, &temp, &on)) {
		(void)on;
		gamma_temp = temp;
		publish();
		if (open_panel)
			render_panel();
	}
}

static void night_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_NIGHT);
	const char *text = response_text(res);
	if (!text)
		return;
	g_autofree char *raw = g_strndup(text, res->stdout_len);
	bool on = false;
	unsigned temp = 0;
	if (parse_nightlight(raw, &on, &temp)) {
		night_enabled = on;
		night_temp = temp;
		publish();
		if (open_panel)
			render_panel();
	}
}

static void bright_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_BRIGHT);
	const char *text = response_text(res);
	if (!text) {
		bright_supported = false;
		bright_percent = -1;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *raw = g_strndup(text, res->stdout_len);
	bool supported = false;
	int percent = -1;
	parse_brightness(raw, &supported, &percent, NULL, 0);
	bright_supported = supported;
	bright_percent = percent;
	publish();
	if (open_panel)
		render_panel();
}

static void poll_monitors(void)
{
	if (offline || !enabled)
		return;
	start_pane(JOB_MONITORS, "monitors", monitors_done, 5000);
}

static void poll_gamma(void)
{
	if (offline || !enabled)
		return;
	start_pane(JOB_GAMMA, "gamma", gamma_done, 5000);
}

static void poll_nightlight(void)
{
	if (offline || !enabled || jobs[JOB_NIGHT])
		return;
	/* The helper resolves absolute through TAMLINUX_BIN or the
	 * packaged /usr/bin/tamlinux path, which the closed env needs. */
	g_autofree char *helper = dock_tam_helper("tam-toggle-nightlight");
	const char *argv0 = helper ? helper : "/usr/bin/tamlinux/tam-toggle-nightlight";
	bump_spawn();
	g_auto(GStrv) env = closed_env_argv();
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, (char *)argv0);
	g_ptr_array_add(argv, (char *)"--status");
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = {
		.timeout_ms = 5000,
		.max_output = OUTPUT_LIMIT
	};
	jobs[JOB_NIGHT] = tam_exec_start(atom_main_loop(),
		(const char *const *)argv->pdata, &opts, night_done, NULL);
	g_ptr_array_free(argv, true);
}

static void poll_brightness(void)
{
	if (offline || !enabled)
		return;
	const char *const extra[] = { "-m", NULL };
	start_helper(JOB_BRIGHT, "brightnessctl", extra, bright_done, NULL, 5000);
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_ACTION);
	display_refresh();
}

static bool status_tick(void *unused)
{
	(void)unused;
	if (!enabled || offline)
		return false;
	poll_monitors();
	poll_gamma();
	poll_nightlight();
	poll_brightness();
	return true;
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline)
		return true;
	poll_monitors();
	poll_gamma();
	poll_brightness();
	return true;
}

/* ---------- offline fixture ---------- */

static bool load_fixture(void)
{
	const char *path = g_getenv("TAMLINUX_DISPLAY_FIXTURE");
	if (!path || !*path)
		return false;
	json_object *doc = dock_json_read_file(path, OUTPUT_LIMIT, json_type_object, NULL);
	if (!doc)
		return false;
	clear_outputs();
	if (!outputs)
		outputs = g_ptr_array_new_with_free_func(g_free);
	json_object *mons = dock_json_member(doc, "monitors");
	if (json_object_is_type(mons, json_type_array)) {
		size_t n = json_object_array_length(mons);
		for (size_t i = 0; i < n && outputs->len < OUTPUT_MAX; i++) {
			json_object *row = json_object_array_get_idx(mons, i);
			if (!json_object_is_type(row, json_type_object))
				continue;
			const char *name = dock_json_str(row, "name", "");
			if (!name || !*name)
				continue;
			struct display_output *out = g_new0(struct display_output, 1);
			g_strlcpy(out->name, name, sizeof(out->name));
			g_strlcpy(out->description, dock_json_str(row, "description", ""),
				sizeof(out->description));
			out->w = (int)dock_json_num(row, "w", 0);
			out->h = (int)dock_json_num(row, "h", 0);
			out->phys_w = (int)dock_json_num(row, "phys_w", 0);
			out->phys_h = (int)dock_json_num(row, "phys_h", 0);
			out->refresh = (int)dock_json_num(row, "refresh", 0);
			out->scale = dock_json_num(row, "scale", 1.0);
			if (out->scale <= 0.0)
				out->scale = 1.0;
			json_object *flag = dock_json_member(row, "focused");
			out->focused = json_object_is_type(flag, json_type_boolean) &&
				json_object_get_boolean(flag);
			flag = dock_json_member(row, "dpms");
			out->dpms = !json_object_is_type(flag, json_type_boolean) ||
				json_object_get_boolean(flag);
			flag = dock_json_member(row, "enabled");
			out->enabled = !json_object_is_type(flag, json_type_boolean) ||
				json_object_get_boolean(flag);
			g_ptr_array_add(outputs, out);
		}
	}
	json_object *gamma = dock_json_member(doc, "gamma");
	if (json_object_is_type(gamma, json_type_object)) {
		gamma_temp = (unsigned)dock_json_num(gamma, "temperature", 6500);
	}
	json_object *night = dock_json_member(doc, "nightlight");
	if (json_object_is_type(night, json_type_object)) {
		json_object *flag = dock_json_member(night, "enabled");
		night_enabled = json_object_is_type(flag, json_type_boolean) &&
			json_object_get_boolean(flag);
		night_temp = (unsigned)dock_json_num(night, "temperature", 6500);
	}
	bright_supported = false;
	bright_percent = -1;
	json_object *bright = dock_json_member(doc, "brightness");
	if (json_object_is_type(bright, json_type_object)) {
		json_object *flag = dock_json_member(bright, "supported");
		bright_supported = json_object_is_type(flag, json_type_boolean) &&
			json_object_get_boolean(flag);
		if (bright_supported) {
			bright_percent = (int)dock_json_num(bright, "percent", 0);
			if (bright_percent < 0)
				bright_percent = 0;
			if (bright_percent > 100)
				bright_percent = 100;
		}
	}
	json_object_put(doc);
	publish();
	return true;
}

/* ---------- actions ---------- */

void display_toggle_nightlight(void)
{
	if (offline) {
		night_enabled = !night_enabled;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *helper = dock_tam_helper("tam-toggle-nightlight");
	const char *argv[] = {
		helper ? helper : "tam-toggle-nightlight", NULL
	};
	start_helper(JOB_ACTION, argv[0], &argv[1], action_done, NULL, 5000);
}

static void step_brightness(atom_widget *button, void *data)
{
	(void)button;
	int delta = GPOINTER_TO_INT(data);
	if (!bright_supported)
		return;
	if (offline) {
		bright_percent += delta * 5;
		if (bright_percent < 0)
			bright_percent = 0;
		if (bright_percent > 100)
			bright_percent = 100;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *arg = g_strdup(delta < 0 ? "5%-" : "5%+");
	const char *const extra[] = { "--quiet", "set", arg, NULL };
	start_helper(JOB_ACTION, "brightnessctl", extra, action_done, NULL, 5000);
}

static void toggle_clicked(atom_widget *button, void *data)
{
	(void)button;
	(void)data;
	display_toggle_nightlight();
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

	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon = atom_label_add(hero, DISPLAY_GLYPH);
	atom_style(icon, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	atom_widget *title = atom_label_add(hero_text, "Display");
	atom_style(title, "title");
	g_autofree char *meta = g_strdup_printf("%u output%s · %uK",
		outputs ? outputs->len : 0, (outputs && outputs->len == 1) ? "" : "s",
		gamma_temp);
	atom_widget *meta_l = atom_label_add(hero_text, meta);
	atom_style(meta_l, "muted");

	/* OUTPUTS */
	atom_widget *out_head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(out_head, 0);
	atom_box_spacing_set(out_head, 8);
	atom_widget *out_title = atom_label_add(out_head, "OUTPUTS");
	atom_style(out_title, "heading");
	atom_expand(out_title, 1, 0);
	if (!outputs || outputs->len == 0) {
		atom_widget *empty = atom_label_add(col, "No outputs");
		atom_style(empty, "muted");
	} else {
		for (guint i = 0; i < outputs->len; i++) {
			struct display_output *out = g_ptr_array_index(outputs, i);
			g_autofree char *line = describe_output(out);
			atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
			atom_box_padding_set(row, 0);
			atom_box_spacing_set(row, 8);
			atom_widget *name = atom_label_add(row, line);
			if (!out->dpms || !out->enabled)
				atom_style(name, "muted");
			atom_expand(name, 1, 0);
			if (out->description[0]) {
				atom_widget *desc = atom_label_add(col, out->description);
				atom_style(desc, "muted");
			}
		}
	}

	/* NIGHT LIGHT */
	atom_separator_add(col);
	atom_widget *night_head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(night_head, 0);
	atom_box_spacing_set(night_head, 8);
	atom_widget *night_title = atom_label_add(night_head, "NIGHT LIGHT");
	atom_style(night_title, "heading");
	atom_expand(night_title, 1, 0);
	g_autofree char *night_meta = g_strdup_printf("%s · %uK",
		night_enabled ? "On" : "Off", night_temp);
	atom_widget *night_meta_l = atom_label_add(night_head, night_meta);
	atom_style(night_meta_l, "muted");
	atom_widget *tog = dock_button_add(col,
		night_enabled ? "Turn off" : "Turn on", toggle_clicked, NULL);
	if (tog)
		atom_tooltip_set(tog, night_enabled ? "Disable night light" :
			"Enable night light");

	/* BRIGHTNESS */
	atom_separator_add(col);
	atom_widget *bright_head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(bright_head, 0);
	atom_box_spacing_set(bright_head, 8);
	atom_widget *bright_title = atom_label_add(bright_head, "BRIGHTNESS");
	atom_style(bright_title, "heading");
	atom_expand(bright_title, 1, 0);
	if (bright_supported && bright_percent >= 0) {
		g_autofree char *pct = g_strdup_printf("%d%%", bright_percent);
		atom_widget *pct_l = atom_label_add(bright_head, pct);
		atom_style(pct_l, "muted");
		atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(row, 0);
		atom_box_spacing_set(row, 8);
		atom_widget *dim = dock_button_add(row, "Dimmer", step_brightness,
			GINT_TO_POINTER(-1));
		if (dim)
			atom_tooltip_set(dim, "Lower brightness by 5%");
		atom_widget *up = dock_button_add(row, "Brighter", step_brightness,
			GINT_TO_POINTER(1));
		if (up)
			atom_tooltip_set(up, "Raise brightness by 5%");
	} else {
		atom_widget *empty = atom_label_add(col,
			"Brightness not supported on this hardware");
		atom_style(empty, "muted");
	}

	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.display v" DISPLAY_VERSION);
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
	g_free(view);
}

bool display_panel(atom_widget *parent, void (*close_cb)(void))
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
	struct panel_view *view = g_new0(struct panel_view, 1);
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		g_free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	if (offline)
		load_fixture();
	else {
		poll_monitors();
		poll_gamma();
		poll_brightness();
	}
	render_panel();
	view->poll_timer = atom_loop_timer(atom_main_loop(), PANEL_POLL_MS, panel_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void display_refresh(void)
{
	if (offline)
		load_fixture();
	else {
		poll_monitors();
		poll_gamma();
		poll_nightlight();
		poll_brightness();
	}
	if (open_panel)
		render_panel();
}

bool display_visible(void)
{
	return true;
}

const char *display_label(void)
{
	return DISPLAY_GLYPH;
}

const char *display_tooltip(void)
{
	return tooltip ? tooltip : "No outputs\n\ntamlinux.display v" DISPLAY_VERSION;
}

void display_update(json_object *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = g_strcmp0(g_getenv("TAMLINUX_DISPLAY_OFFLINE"), "1") == 0;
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
			poll_monitors();
			poll_gamma();
			poll_nightlight();
			poll_brightness();
			if (!status_timer && atom_main_loop())
				status_timer = atom_loop_timer(atom_main_loop(), STATUS_POLL_MS,
					status_tick, NULL);
		}
	}
}

void display_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = g_strcmp0(g_getenv("TAMLINUX_DISPLAY_OFFLINE"), "1") == 0;
	spawn_count_env = g_strdup(g_getenv("TAMLINUX_DISPLAY_SPAWN_COUNT"));
	gamma_temp = 6500;
	night_enabled = false;
	night_temp = 6500;
	bright_supported = false;
	bright_percent = -1;
	if (!outputs)
		outputs = g_ptr_array_new_with_free_func(g_free);
	if (offline)
		load_fixture();
	else
		publish();
}

void display_stop(void)
{
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	for (int i = 0; i <= JOB_LAST; i++)
		clear_job(i);
	g_clear_pointer(&outputs, g_ptr_array_unref);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&spawn_count_env, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	gamma_temp = 6500;
	night_enabled = false;
	night_temp = 6500;
	bright_supported = false;
	bright_percent = -1;
}

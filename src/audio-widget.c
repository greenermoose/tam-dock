/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "audio-widget.h"
#include "dock-util.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

#define AUDIO_VERSION "0.3.5"
#define STATUS_POLL_MS 4000
#define PANEL_POLL_MS 1500
#define VOLSINK_POLL_MS 15000
#define AVAIL_POLL_MS 5000
#define OUTPUT_LIMIT 1048576
#define DEVICE_LIMIT 128

enum job_kind {
	JOB_NONE = 0,
	JOB_STATUS,
	JOB_VOLSINK,
	JOB_AVAIL,
	JOB_ACTION,
	JOB_LAST = JOB_ACTION
};

enum vol_side {
	VOL_OUTPUT = 1,
	VOL_INPUT = 2
};

struct audio_device {
	uint32_t index;
	char name[256];
	char description[256];
	char nick[256];
	char icon[128];
	char product[128];
	double volume;
	bool muted;
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	void (*close_cb)(void);
	int poll_timer;
	int avail_timer;
};

static void (*changed_cb)(void);
static bool enabled;
static bool offline;
static char *tooltip;
static char glyph_buf[16];
static char default_sink[256];
static char default_source[256];
static char volume_sink_name[256];
static GPtrArray *sinks;
static GPtrArray *sources;
static GHashTable *sink_available; /* name -> gboolean present; missing means available */
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_LAST + 1];
static int status_timer;
static int volsink_timer;
static char *spawn_count_env;
static int vol_bar_width[3];

/* ---------- pure helpers (unit-tested) ---------- */

static double clamp01(double v)
{
	if (v < 0.0)
		return 0.0;
	if (v > 1.0)
		return 1.0;
	return v;
}

static const char *output_volume_name(double volume, bool muted)
{
	if (muted)
		return "Muted";
	int p = (int)lround(volume * 100.0);
	if (p == 0)
		return "Silenced";
	if (p >= 100)
		return "Concert hall";
	if (p >= 85)
		return "Party mode";
	if (p >= 70)
		return "Cranked up";
	if (p >= 50)
		return "Steady groove";
	if (p >= 30)
		return "Easy listening";
	if (p >= 15)
		return "Murmur";
	return "Whisper";
}

static void parse_sink_availability(const char *raw, GHashTable *out)
{
	g_hash_table_remove_all(out);
	g_auto(GStrv) lines = g_strsplit(raw ? raw : "", "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		const char *line = g_strstrip(lines[i]);
		if (!*line)
			continue;
		g_auto(GStrv) parts = g_strsplit(line, "\t", 3);
		if (!parts[0] || !parts[1])
			continue;
		gboolean available = strcmp(parts[1], "0") != 0;
		g_hash_table_insert(out, g_strdup(parts[0]), GINT_TO_POINTER(available ? 1 : 0));
	}
}

static char *friendly_device_label(const char *text)
{
	g_autofree char *label = g_strdup(text ? text : "");
	g_strstrip(label);
	GRegex *re;
	GError *err = NULL;
	re = g_regex_new("^sof-soundwire\\s+", G_REGEX_CASELESS, 0, &err);
	if (re) {
		char *next = g_regex_replace(re, label, -1, 0, "", 0, NULL);
		g_regex_unref(re);
		g_free(label);
		label = next;
	}
	g_clear_error(&err);
	re = g_regex_new("^built-?in audio\\s+", G_REGEX_CASELESS, 0, &err);
	if (re) {
		char *next = g_regex_replace(re, label, -1, 0, "", 0, NULL);
		g_regex_unref(re);
		g_free(label);
		label = next;
	}
	g_clear_error(&err);
	re = g_regex_new("\\s+Output$", G_REGEX_CASELESS, 0, &err);
	if (re) {
		char *next = g_regex_replace(re, label, -1, 0, "", 0, NULL);
		g_regex_unref(re);
		g_free(label);
		label = next;
	}
	g_clear_error(&err);
	re = g_regex_new("\\s+Input$", G_REGEX_CASELESS, 0, &err);
	if (re) {
		char *next = g_regex_replace(re, label, -1, 0, "", 0, NULL);
		g_regex_unref(re);
		g_free(label);
		label = next;
	}
	g_clear_error(&err);
	re = g_regex_new("\\bMicrophones\\b", 0, 0, &err);
	if (re) {
		char *next = g_regex_replace(re, label, -1, 0, "Microphone", 0, NULL);
		g_regex_unref(re);
		g_free(label);
		label = next;
	}
	g_clear_error(&err);
	g_strstrip(label);
	return g_steal_pointer(&label);
}

static char *device_blob(const struct audio_device *dev)
{
	return g_strdup_printf("%s %s %s %s %s",
		dev->name, dev->description, dev->nick, dev->icon, dev->product);
}

static char *node_label(const struct audio_device *dev)
{
	if (!dev)
		return g_strdup("Unknown");
	g_autofree char *nick = friendly_device_label(dev->nick);
	if (nick && *nick)
		return g_steal_pointer(&nick);
	g_autofree char *desc = friendly_device_label(dev->description);
	if (desc && *desc)
		return g_steal_pointer(&desc);
	g_autofree char *name = friendly_device_label(dev->name);
	if (name && *name)
		return g_steal_pointer(&name);
	return g_strdup("Unknown");
}

static bool blob_has(const char *blob, const char *needle)
{
	return blob && needle && *needle && strstr(blob, needle) != NULL;
}

static bool is_headphones(const struct audio_device *dev)
{
	if (!dev)
		return false;
	g_autofree char *blob = device_blob(dev);
	g_autofree char *lower = g_ascii_strdown(blob, -1);
	return blob_has(lower, "headphone") || blob_has(lower, "headset") ||
		blob_has(lower, "earbud") || blob_has(lower, "earphone") ||
		blob_has(lower, "airpod");
}

static const char *sink_glyph(const struct audio_device *dev)
{
	if (!dev)
		return AUDIO_GLYPH_SPEAKER;
	if (is_headphones(dev))
		return AUDIO_GLYPH_HEADPHONES;
	g_autofree char *blob = device_blob(dev);
	g_autofree char *lower = g_ascii_strdown(blob, -1);
	if (blob_has(lower, "bluetooth"))
		return AUDIO_GLYPH_BT;
	if (blob_has(lower, "hdmi") || blob_has(lower, "display"))
		return AUDIO_GLYPH_DISPLAY;
	return AUDIO_GLYPH_SPEAKER;
}

static const char *source_glyph(const struct audio_device *dev)
{
	if (!dev)
		return AUDIO_GLYPH_MIC;
	g_autofree char *blob = device_blob(dev);
	g_autofree char *lower = g_ascii_strdown(blob, -1);
	if (blob_has(lower, "headset"))
		return AUDIO_GLYPH_HEADPHONES;
	if (blob_has(lower, "bluetooth"))
		return AUDIO_GLYPH_BT;
	if (blob_has(lower, "webcam") || blob_has(lower, "camera"))
		return AUDIO_GLYPH_CAMERA;
	return AUDIO_GLYPH_MIC;
}

static const char *output_icon(const struct audio_device *sink, double volume, bool muted)
{
	if (!sink)
		return AUDIO_GLYPH_MUTE;
	if (is_headphones(sink))
		return AUDIO_GLYPH_HEADPHONES;
	if (muted)
		return AUDIO_GLYPH_MUTE;
	if (volume >= 0.67)
		return AUDIO_GLYPH_HIGH;
	if (volume >= 0.34)
		return AUDIO_GLYPH_MED;
	if (volume > 0.0)
		return AUDIO_GLYPH_LOW;
	return AUDIO_GLYPH_MUTE;
}

static bool is_monitor_source(const char *name)
{
	return name && g_str_has_suffix(name, ".monitor");
}

static bool sink_is_available(const char *name)
{
	if (!sink_available || !name)
		return true;
	gpointer val = g_hash_table_lookup(sink_available, name);
	if (!val && !g_hash_table_contains(sink_available, name))
		return true;
	return GPOINTER_TO_INT(val) != 0;
}

/* ---------- device list helpers ---------- */

static void free_device(gpointer p)
{
	g_free(p);
}

static void clear_devices(GPtrArray **list)
{
	if (*list)
		g_ptr_array_set_size(*list, 0);
}

static struct audio_device *find_by_name(GPtrArray *list, const char *name)
{
	if (!list || !name || !*name)
		return NULL;
	for (guint i = 0; i < list->len; i++) {
		struct audio_device *d = g_ptr_array_index(list, i);
		if (!strcmp(d->name, name))
			return d;
	}
	return NULL;
}

static struct audio_device *volume_sink(void)
{
	struct audio_device *dev = find_by_name(sinks, volume_sink_name);
	if (dev)
		return dev;
	return find_by_name(sinks, default_sink);
}

static struct audio_device *default_source_dev(void)
{
	return find_by_name(sources, default_source);
}

static double channel_volume(json_object *volume)
{
	if (!json_object_is_type(volume, json_type_object))
		return 0.0;
	double best = 0.0;
	json_object_object_foreach(volume, key, val) {
		(void)key;
		const char *pct = dock_json_str(val, "value_percent", NULL);
		if (!pct || !*pct)
			continue;
		double v = g_ascii_strtod(pct, NULL) / 100.0;
		if (v > best)
			best = v;
	}
	return clamp01(best);
}

static void fill_device_from_json(struct audio_device *dev, json_object *row)
{
	dev->index = (uint32_t)dock_json_num(row, "index", 0);
	g_strlcpy(dev->name, dock_json_str(row, "name", ""), sizeof(dev->name));
	g_strlcpy(dev->description, dock_json_str(row, "description", ""),
		sizeof(dev->description));
	json_object *props = dock_json_member(row, "properties");
	if (json_object_is_type(props, json_type_object)) {
		g_strlcpy(dev->nick, dock_json_str(props, "node.nick",
			dock_json_str(props, "device.profile.description", "")),
			sizeof(dev->nick));
		g_strlcpy(dev->icon, dock_json_str(props, "device.icon_name",
			dock_json_str(props, "device.icon-name", "")),
			sizeof(dev->icon));
		g_strlcpy(dev->product, dock_json_str(props, "device.product.name", ""),
			sizeof(dev->product));
		if (!dev->description[0])
			g_strlcpy(dev->description,
				dock_json_str(props, "node.description", ""),
				sizeof(dev->description));
	}
	dev->volume = channel_volume(dock_json_member(row, "volume"));
	json_object *mute = dock_json_member(row, "mute");
	dev->muted = json_object_is_type(mute, json_type_boolean) &&
		json_object_get_boolean(mute);
}

static void load_devices_array(GPtrArray *list, json_object *arr, bool sources_mode)
{
	if (!json_object_is_type(arr, json_type_array))
		return;
	size_t n = json_object_array_length(arr);
	for (size_t i = 0; i < n && list->len < DEVICE_LIMIT; i++) {
		json_object *row = json_object_array_get_idx(arr, i);
		if (!json_object_is_type(row, json_type_object))
			continue;
		const char *name = dock_json_str(row, "name", "");
		if (!name || !*name)
			continue;
		if (sources_mode) {
			if (is_monitor_source(name))
				continue;
			if (!strcmp(name, "quickshell"))
				continue;
		}
		struct audio_device *dev = g_new0(struct audio_device, 1);
		fill_device_from_json(dev, row);
		if (!dev->name[0]) {
			g_free(dev);
			continue;
		}
		g_ptr_array_add(list, dev);
	}
}

/* ---------- publish ---------- */

static char *line_for_device(const char *prefix, const struct audio_device *dev)
{
	if (!dev)
		return g_strdup_printf("%s: none", prefix);
	g_autofree char *label = node_label(dev);
	if (dev->muted)
		return g_strdup_printf("%s: %s Muted", prefix, label);
	return g_strdup_printf("%s: %s %d%%", prefix, label,
		(int)lround(dev->volume * 100.0));
}

static char *build_tooltip(void)
{
	struct audio_device *out = volume_sink();
	struct audio_device *in = default_source_dev();
	g_autofree char *out_line = line_for_device("Output", out);
	g_autofree char *in_line = line_for_device("Input", in);
	return g_strdup_printf("%s\n%s\n\ntamlinux.audio v%s",
		out_line, in_line, AUDIO_VERSION);
}

static void publish(void)
{
	struct audio_device *out = volume_sink();
	g_strlcpy(glyph_buf,
		output_icon(out, out ? out->volume : 0.0, out ? out->muted : true),
		sizeof(glyph_buf));
	g_free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

/* ---------- closed-env spawn ---------- */

static char **closed_env_argv(void)
{
	static const char *const keys[] = {
		"HOME", "LC_ALL", "LANG", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME",
		"XDG_STATE_HOME", "XDG_CACHE_HOME", "DBUS_SYSTEM_BUS_ADDRESS",
		"DBUS_SESSION_BUS_ADDRESS", "PULSE_SERVER", "PULSE_RUNTIME_PATH",
		"PIPEWIRE_RUNTIME_DIR", NULL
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

static bool start_helper(enum job_kind kind, const char *const argv_tail[],
	tam_exec_done_fn done, void *data, int timeout_ms)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	g_auto(GStrv) env = closed_env_argv();
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	for (size_t i = 0; argv_tail[i]; i++)
		g_ptr_array_add(argv, (char *)argv_tail[i]);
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

static void start_detached(const char *const argv[])
{
	if (offline)
		return;
	bump_spawn();
	tam_spawn_detached(argv);
}

/* ---------- parsers ---------- */

static void parse_status_payload(const char *raw)
{
	default_sink[0] = '\0';
	default_source[0] = '\0';
	clear_devices(&sinks);
	clear_devices(&sources);
	if (!sinks)
		sinks = g_ptr_array_new_with_free_func(free_device);
	if (!sources)
		sources = g_ptr_array_new_with_free_func(free_device);
	if (!raw || !*raw)
		return;

	const char *sinks_mark = strstr(raw, "---SINKS---\n");
	const char *sources_mark = strstr(raw, "---SOURCES---\n");
	g_autofree char *header = NULL;
	if (sinks_mark)
		header = g_strndup(raw, (size_t)(sinks_mark - raw));
	else
		header = g_strdup(raw);

	g_auto(GStrv) lines = g_strsplit(header, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		g_auto(GStrv) parts = g_strsplit(lines[i], "\t", 3);
		if (!parts[0])
			continue;
		if (!strcmp(parts[0], "DEFAULT_SINK") && parts[1])
			g_strlcpy(default_sink, parts[1], sizeof(default_sink));
		else if (!strcmp(parts[0], "DEFAULT_SOURCE") && parts[1])
			g_strlcpy(default_source, parts[1], sizeof(default_source));
	}

	if (sinks_mark) {
		const char *json = sinks_mark + strlen("---SINKS---\n");
		size_t len = sources_mark ? (size_t)(sources_mark - json) : strlen(json);
		while (len > 0 && (json[len - 1] == '\n' || json[len - 1] == '\r'))
			len--;
		g_autofree char *copy = g_strndup(json, len);
		json_object *arr = dock_json_parse_strict(copy, strlen(copy), json_type_array);
		if (arr) {
			load_devices_array(sinks, arr, false);
			json_object_put(arr);
		}
	}
	if (sources_mark) {
		const char *json = sources_mark + strlen("---SOURCES---\n");
		size_t len = strlen(json);
		while (len > 0 && (json[len - 1] == '\n' || json[len - 1] == '\r'))
			len--;
		g_autofree char *copy = g_strndup(json, len);
		json_object *arr = dock_json_parse_strict(copy, strlen(copy), json_type_array);
		if (arr) {
			load_devices_array(sources, arr, true);
			json_object_put(arr);
		}
	}
}

static bool load_fixture(void)
{
	const char *path = g_getenv("TAMLINUX_AUDIO_FIXTURE");
	if (!path || !*path)
		return false;
	json_object *doc = dock_json_read_file(path, OUTPUT_LIMIT, json_type_object, NULL);
	if (!doc)
		return false;
	g_strlcpy(default_sink, dock_json_str(doc, "default_sink", ""), sizeof(default_sink));
	g_strlcpy(default_source, dock_json_str(doc, "default_source", ""),
		sizeof(default_source));
	g_strlcpy(volume_sink_name, dock_json_str(doc, "volume_sink", default_sink),
		sizeof(volume_sink_name));
	clear_devices(&sinks);
	clear_devices(&sources);
	if (!sinks)
		sinks = g_ptr_array_new_with_free_func(free_device);
	if (!sources)
		sources = g_ptr_array_new_with_free_func(free_device);
	if (!sink_available)
		sink_available = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_hash_table_remove_all(sink_available);
	load_devices_array(sinks, dock_json_member(doc, "sinks"), false);
	load_devices_array(sources, dock_json_member(doc, "sources"), true);
	json_object *avail = dock_json_member(doc, "availability");
	if (json_object_is_type(avail, json_type_object)) {
		json_object_object_foreach(avail, key, val) {
			gboolean ok = true;
			if (json_object_is_type(val, json_type_boolean))
				ok = json_object_get_boolean(val);
			else if (json_object_is_type(val, json_type_int))
				ok = json_object_get_int(val) != 0;
			else if (json_object_is_type(val, json_type_string))
				ok = strcmp(json_object_get_string(val), "0") != 0;
			g_hash_table_insert(sink_available, g_strdup(key),
				GINT_TO_POINTER(ok ? 1 : 0));
		}
	}
	json_object_put(doc);
	publish();
	return true;
}

/* ---------- live helpers ---------- */

static const char *status_script =
	"printf 'DEFAULT_SINK\\t%s\\n' \"$(pactl get-default-sink 2>/dev/null)\"; "
	"printf 'DEFAULT_SOURCE\\t%s\\n' \"$(pactl get-default-source 2>/dev/null)\"; "
	"printf '%s\\n' '---SINKS---'; "
	"pactl -f json list sinks 2>/dev/null || printf '[]\\n'; "
	"printf '%s\\n' '---SOURCES---'; "
	"pactl -f json list sources 2>/dev/null || printf '[]\\n'";

static void status_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_STATUS);
	if (!res || !res->stdout_buf)
		return;
	g_autofree char *raw = g_strndup(res->stdout_buf, res->stdout_len);
	parse_status_payload(raw);
	publish();
	if (open_panel)
		render_panel();
}

static void poll_status(void)
{
	if (offline || !enabled)
		return;
	const char *argv[] = { "/bin/sh", "-c", status_script, NULL };
	start_helper(JOB_STATUS, argv, status_done, NULL, 12000);
}

static void volsink_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_VOLSINK);
	if (!res || !res->stdout_buf)
		return;
	g_autofree char *raw = g_strndup(res->stdout_buf, res->stdout_len);
	g_strstrip(raw);
	if (*raw)
		g_strlcpy(volume_sink_name, raw, sizeof(volume_sink_name));
	publish();
	if (open_panel)
		render_panel();
}

static void poll_volsink(void)
{
	if (offline || !enabled)
		return;
	g_autofree char *helper = dock_tam_helper("tam-audio-output-sink");
	const char *argv[] = {
		helper ? helper : "tam-audio-output-sink", NULL
	};
	start_helper(JOB_VOLSINK, argv, volsink_done, NULL, 5000);
}

static void avail_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_AVAIL);
	if (!res || !res->stdout_buf)
		return;
	if (!sink_available)
		sink_available = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autofree char *raw = g_strndup(res->stdout_buf, res->stdout_len);
	parse_sink_availability(raw, sink_available);
	if (open_panel)
		render_panel();
}

static void poll_availability(void)
{
	if (offline || !enabled || !open_panel)
		return;
	g_autofree char *helper = dock_tam_helper("tam-audio-sink-availability");
	const char *argv[] = {
		helper ? helper : "tam-audio-sink-availability", NULL
	};
	start_helper(JOB_AVAIL, argv, avail_done, NULL, 5000);
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_ACTION);
	audio_refresh();
}

static bool status_tick(void *unused)
{
	(void)unused;
	if (!enabled || offline)
		return false;
	poll_status();
	return true;
}

static bool volsink_tick(void *unused)
{
	(void)unused;
	if (!enabled || offline)
		return false;
	poll_volsink();
	return true;
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline)
		return true;
	poll_status();
	return true;
}

static bool avail_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (!offline)
		poll_availability();
	return true;
}

/* ---------- actions ---------- */

static void free_name(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static bool any_audible(void)
{
	struct audio_device *out = volume_sink();
	struct audio_device *in = default_source_dev();
	bool out_ok = out && !out->muted;
	bool in_ok = in && !in->muted;
	return out_ok || in_ok;
}

static void set_device_mute(struct audio_device *dev, bool muted, bool is_source)
{
	if (!dev)
		return;
	if (offline) {
		dev->muted = muted;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *cmd = g_strdup_printf(
		"pactl set-%s-mute %s %s",
		is_source ? "source" : "sink",
		dev->name,
		muted ? "1" : "0");
	const char *argv[] = { "/bin/sh", "-c", cmd, NULL };
	start_helper(JOB_ACTION, argv, action_done, NULL, 5000);
}

static void set_device_volume(struct audio_device *dev, double volume, bool is_source)
{
	if (!dev)
		return;
	volume = clamp01(volume);
	if (offline) {
		dev->volume = volume;
		if (volume > 0.0)
			dev->muted = false;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	int pct = (int)lround(volume * 100.0);
	g_autofree char *cmd = g_strdup_printf(
		"pactl set-%s-mute %s 0; pactl set-%s-volume %s %d%%",
		is_source ? "source" : "sink",
		dev->name,
		is_source ? "source" : "sink",
		dev->name,
		pct);
	const char *argv[] = { "/bin/sh", "-c", cmd, NULL };
	start_helper(JOB_ACTION, argv, action_done, NULL, 5000);
}

void audio_toggle_mute(void)
{
	bool mute = any_audible();
	struct audio_device *out = volume_sink();
	struct audio_device *in = default_source_dev();
	if (offline) {
		if (out)
			out->muted = mute;
		if (in)
			in->muted = mute;
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	if (!out && !in)
		return;
	GString *cmd = g_string_new(NULL);
	if (out)
		g_string_append_printf(cmd, "pactl set-sink-mute %s %s;", out->name,
			mute ? "1" : "0");
	if (in)
		g_string_append_printf(cmd, "pactl set-source-mute %s %s;", in->name,
			mute ? "1" : "0");
	const char *argv[] = { "/bin/sh", "-c", cmd->str, NULL };
	start_helper(JOB_ACTION, argv, action_done, NULL, 5000);
	g_string_free(cmd, true);
}

static void toggle_mute_clicked(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	audio_toggle_mute();
}

static void set_default_sink(atom_widget *button, void *data)
{
	(void)button;
	char *name = data;
	struct audio_device *dev = find_by_name(sinks, name);
	if (!dev)
		return;
	if (offline) {
		g_strlcpy(default_sink, name, sizeof(default_sink));
		if (!volume_sink_name[0])
			g_strlcpy(volume_sink_name, name, sizeof(volume_sink_name));
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *helper = dock_tam_helper("tam-audio-output-set-default");
	g_autofree char *id = g_strdup_printf("%u", (unsigned)dev->index);
	const char *argv[] = {
		helper ? helper : "tam-audio-output-set-default",
		id, name, NULL
	};
	start_detached(argv);
	g_strlcpy(default_sink, name, sizeof(default_sink));
	publish();
	if (open_panel)
		render_panel();
	poll_volsink();
}

static void set_default_source(atom_widget *button, void *data)
{
	(void)button;
	char *name = data;
	struct audio_device *dev = find_by_name(sources, name);
	if (!dev)
		return;
	if (offline) {
		g_strlcpy(default_source, name, sizeof(default_source));
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *helper = dock_tam_helper("tam-audio-input-set-default");
	g_autofree char *id = g_strdup_printf("%u", (unsigned)dev->index);
	const char *argv[] = {
		helper ? helper : "tam-audio-input-set-default",
		id, name, NULL
	};
	start_detached(argv);
	g_strlcpy(default_source, name, sizeof(default_source));
	publish();
	if (open_panel)
		render_panel();
}

/* ---------- volume canvas ---------- */

static void draw_vol(atom_widget *canvas, struct atom_surface *s, struct atom_rect a,
	void *data)
{
	enum vol_side side = (enum vol_side)GPOINTER_TO_INT(data);
	struct audio_device *dev = side == VOL_INPUT ? default_source_dev() : volume_sink();
	double vol = dev ? clamp01(dev->volume) : 0.0;
	bool muted = !dev || dev->muted;
	atom_color track = atom_widget_color(canvas, "bg");
	atom_color fill = atom_widget_color(canvas, "accent");
	atom_color muted_fill = atom_widget_color(canvas, "muted");
	int radius = atom_widget_px(canvas, 4);
	if (side == VOL_OUTPUT || side == VOL_INPUT)
		vol_bar_width[side] = a.w;
	atom_draw_rrect(s, a, radius, track);
	int fill_w = (int)lround((a.w) * (muted ? 0.0 : vol));
	if (fill_w > 0) {
		struct atom_rect bar = { a.x, a.y, fill_w, a.h };
		atom_draw_rrect(s, bar, radius, muted ? muted_fill : fill);
	}
}

static bool vol_input(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	enum vol_side side = (enum vol_side)GPOINTER_TO_INT(data);
	if (in->type != ATOM_CANVAS_PRESS)
		return false;
	struct audio_device *dev = side == VOL_INPUT ? default_source_dev() : volume_sink();
	if (!dev)
		return true;
	if (in->button == ATOM_POINTER_RIGHT) {
		set_device_mute(dev, !dev->muted, side == VOL_INPUT);
		return true;
	}
	if (in->button != ATOM_POINTER_LEFT)
		return false;
	int w = (side == VOL_OUTPUT || side == VOL_INPUT) ? vol_bar_width[side] : 0;
	if (w <= 0)
		return true;
	double frac = clamp01((double)in->x / (double)w);
	set_device_volume(dev, frac, side == VOL_INPUT);
	atom_canvas_redraw(canvas);
	return true;
}

static void add_volume_bar(atom_widget *parent, enum vol_side side)
{
	atom_widget *canvas = atom_canvas_add(parent, draw_vol, GINT_TO_POINTER(side));
	if (!canvas)
		return;
	atom_expand(canvas, 1, 0);
	atom_min_size(canvas, 0, 18);
	atom_canvas_input_set(canvas, vol_input, GINT_TO_POINTER(side));
	atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_POINTER);
	atom_tooltip_set(canvas, "Click to set volume · right-click to mute");
}

static void add_device_row(atom_widget *col, struct audio_device *dev, bool is_source,
	bool active)
{
	atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
	if (!row)
		return;
	atom_box_padding_set(row, 0);
	atom_box_spacing_set(row, 8);
	const char *glyph = is_source ? source_glyph(dev) : sink_glyph(dev);
	atom_widget *icon = atom_label_add(row, glyph);
	atom_style(icon, active ? "accent" : "muted");
	g_autofree char *label = node_label(dev);
	char *name = g_strdup(dev->name);
	atom_widget *btn = dock_button_add(row, label,
		is_source ? set_default_source : set_default_sink, name);
	if (btn) {
		atom_style(btn, active ? "accent" : "flat");
		atom_expand(btn, 1, 0);
		atom_on(btn, ATOM_DESTROY, free_name, name);
		atom_tooltip_set(btn, active ? "Current default" : "Set as default");
	} else {
		g_free(name);
	}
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

	struct audio_device *out = volume_sink();
	struct audio_device *in = default_source_dev();
	const char *icon = output_icon(out, out ? out->volume : 0.0, out ? out->muted : true);

	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon_l = atom_label_add(hero, icon);
	atom_style(icon_l, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	atom_widget *title = atom_label_add(hero_text, "Audio");
	atom_style(title, "title");
	g_autofree char *mood = g_ascii_strup(output_volume_name(
		out ? out->volume : 0.0, out ? out->muted : true), -1);
	atom_widget *meta = atom_label_add(hero_text, mood);
	atom_style(meta, "muted");
	atom_widget *tog = dock_button_add(hero, any_audible() ? "Mute" : "Unmute",
		toggle_mute_clicked, NULL);
	if (tog)
		atom_tooltip_set(tog, any_audible() ? "Mute output and input" :
			"Unmute output and input");

	atom_separator_add(col);

	/* OUTPUT */
	atom_widget *out_head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(out_head, 0);
	atom_box_spacing_set(out_head, 8);
	atom_widget *out_title = atom_label_add(out_head, "OUTPUT");
	atom_style(out_title, "heading");
	atom_expand(out_title, 1, 0);
	g_autofree char *out_pct = out ?
		g_strdup_printf("%d%%", (int)lround(out->volume * 100.0)) : g_strdup("—");
	atom_widget *out_pct_l = atom_label_add(out_head, out_pct);
	atom_style(out_pct_l, "muted");
	if (out)
		add_volume_bar(col, VOL_OUTPUT);
	else {
		atom_widget *empty = atom_label_add(col, "No audio output");
		atom_style(empty, "muted");
	}
	bool showed_sink = false;
	if (sinks) {
		for (guint i = 0; i < sinks->len; i++) {
			struct audio_device *d = g_ptr_array_index(sinks, i);
			bool is_default = default_sink[0] && !strcmp(d->name, default_sink);
			if (!is_default && !sink_is_available(d->name))
				continue;
			add_device_row(col, d, false, is_default);
			showed_sink = true;
		}
	}
	if (out && !showed_sink)
		add_device_row(col, out, false, true);

	/* INPUT */
	bool has_input = (sources && sources->len > 0) || in != NULL;
	if (has_input) {
		atom_separator_add(col);
		atom_widget *in_head = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(in_head, 0);
		atom_box_spacing_set(in_head, 8);
		atom_widget *in_title = atom_label_add(in_head, "INPUT");
		atom_style(in_title, "heading");
		atom_expand(in_title, 1, 0);
		g_autofree char *in_pct = in ?
			g_strdup_printf("%d%%", (int)lround(in->volume * 100.0)) :
			g_strdup("—");
		atom_widget *in_pct_l = atom_label_add(in_head, in_pct);
		atom_style(in_pct_l, "muted");
		if (in)
			add_volume_bar(col, VOL_INPUT);
		else {
			atom_widget *empty = atom_label_add(col, "No audio input");
			atom_style(empty, "muted");
		}
		if (sources) {
			for (guint i = 0; i < sources->len; i++) {
				struct audio_device *d = g_ptr_array_index(sources, i);
				bool is_default = default_source[0] &&
					!strcmp(d->name, default_source);
				add_device_row(col, d, true, is_default);
			}
		}
	}

	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.audio v" AUDIO_VERSION);
	atom_style(ver, "muted");
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->poll_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->poll_timer);
	if (view->avail_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->avail_timer);
	if (open_panel == view)
		open_panel = NULL;
	g_free(view);
}

bool audio_panel(atom_widget *parent, void (*close_cb)(void))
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
		poll_status();
		poll_volsink();
		poll_availability();
	}
	render_panel();
	view->poll_timer = atom_loop_timer(atom_main_loop(), PANEL_POLL_MS, panel_tick, NULL);
	view->avail_timer = atom_loop_timer(atom_main_loop(), AVAIL_POLL_MS, avail_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void audio_refresh(void)
{
	if (offline)
		load_fixture();
	else {
		poll_status();
		poll_volsink();
		if (open_panel)
			poll_availability();
	}
	if (open_panel)
		render_panel();
}

bool audio_visible(void)
{
	return true;
}

const char *audio_label(void)
{
	if (!glyph_buf[0])
		g_strlcpy(glyph_buf, AUDIO_GLYPH_MUTE, sizeof(glyph_buf));
	return glyph_buf;
}

const char *audio_tooltip(void)
{
	return tooltip ? tooltip : "No audio\n\ntamlinux.audio v" AUDIO_VERSION;
}

void audio_update(json_object *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = g_strcmp0(g_getenv("TAMLINUX_AUDIO_OFFLINE"), "1") == 0;
	if (!enabled) {
		if (status_timer) {
			atom_loop_timer_cancel(atom_main_loop(), status_timer);
			status_timer = 0;
		}
		if (volsink_timer) {
			atom_loop_timer_cancel(atom_main_loop(), volsink_timer);
			volsink_timer = 0;
		}
		for (int i = 0; i <= JOB_LAST; i++)
			clear_job(i);
		return;
	}
	if (!was) {
		if (offline) {
			load_fixture();
		} else {
			poll_status();
			poll_volsink();
			if (!status_timer && atom_main_loop())
				status_timer = atom_loop_timer(atom_main_loop(), STATUS_POLL_MS,
					status_tick, NULL);
			if (!volsink_timer && atom_main_loop())
				volsink_timer = atom_loop_timer(atom_main_loop(), VOLSINK_POLL_MS,
					volsink_tick, NULL);
		}
	}
}

void audio_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = g_strcmp0(g_getenv("TAMLINUX_AUDIO_OFFLINE"), "1") == 0;
	spawn_count_env = g_strdup(g_getenv("TAMLINUX_AUDIO_SPAWN_COUNT"));
	default_sink[0] = default_source[0] = volume_sink_name[0] = '\0';
	g_strlcpy(glyph_buf, AUDIO_GLYPH_MUTE, sizeof(glyph_buf));
	if (!sinks)
		sinks = g_ptr_array_new_with_free_func(free_device);
	if (!sources)
		sources = g_ptr_array_new_with_free_func(free_device);
	if (!sink_available)
		sink_available = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	if (offline)
		load_fixture();
	else
		publish();
}

void audio_stop(void)
{
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	if (volsink_timer) {
		atom_loop_timer_cancel(atom_main_loop(), volsink_timer);
		volsink_timer = 0;
	}
	for (int i = 0; i <= JOB_LAST; i++)
		clear_job(i);
	g_clear_pointer(&sinks, g_ptr_array_unref);
	g_clear_pointer(&sources, g_ptr_array_unref);
	g_clear_pointer(&sink_available, g_hash_table_unref);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&spawn_count_env, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	default_sink[0] = default_source[0] = volume_sink_name[0] = '\0';
}

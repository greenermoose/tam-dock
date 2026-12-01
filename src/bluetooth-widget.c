/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "bluetooth-widget.h"
#include "dock-util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

#define BLUETOOTH_VERSION "0.3.4"
#define STATUS_POLL_MS 4000
#define PANEL_POLL_MS 1500
#define DISCOVERY_RETRY_MS 1000
#define PHRASE_MS 2800
#define PENDING_TIMEOUT_MS 20000
#define AUDIO_RETRY_MS 500
#define AUDIO_RETRY_MAX 8
#define OUTPUT_LIMIT 65536
#define DEVICE_LIMIT 128

enum job_kind {
	JOB_NONE = 0,
	JOB_STATUS,
	JOB_ACTION,
	JOB_SCAN,
	JOB_AUDIO,
	JOB_LAST = JOB_AUDIO
};

struct bt_device {
	char address[32];
	char name[256];
	bool connected;
	bool paired;
	bool trusted;
	bool battery_available;
	int battery_percent;
	char pending[16]; /* connecting|disconnecting|forgetting */
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	atom_widget *phrase_label;
	void (*close_cb)(void);
	int poll_timer;
	int phrase_timer;
	int discovery_timer;
	int pending_timer;
	int audio_timer;
	size_t phrase_index;
	bool owes_discovery_stop;
	char audio_address[32];
	char audio_name[256];
	int audio_attempts;
};

static const char *const phrases[] = {
	"Untangling wires", "Streaming vikings", "Pairing mysteries",
	"Herding headsets", "Taming radios", "Summoning speakers",
	"Wrangling codecs", "Polishing packets"
};

static void (*changed_cb)(void);
static bool enabled;
static bool offline;
static bool adapter_present;
static bool powered;
static bool discovering;
static char adapter_address[32];
static char *tooltip;
static char glyph_buf[16];
static GPtrArray *devices;
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_LAST + 1];
static int status_timer;
static char *spawn_count_env;

/* ---------- pure helpers (unit-tested) ---------- */

static bool is_uuid_like(const char *value)
{
	if (!value || !*value)
		return false;
	size_t len = strlen(value);
	if (len == 36) {
		/* 8-4-4-4-12 */
		for (size_t i = 0; i < len; i++) {
			char c = value[i];
			if (i == 8 || i == 13 || i == 18 || i == 23) {
				if (c != '-')
					return false;
			} else if (!g_ascii_isxdigit(c)) {
				return false;
			}
		}
		return true;
	}
	if (len == 32) {
		for (size_t i = 0; i < len; i++)
			if (!g_ascii_isxdigit(value[i]))
				return false;
		return true;
	}
	if (len >= 6 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
		for (size_t i = 2; i < len; i++)
			if (!g_ascii_isxdigit(value[i]))
				return false;
		return true;
	}
	return false;
}

static bool is_address_like(const char *value)
{
	if (!value)
		return false;
	size_t len = strlen(value);
	if (len != 17)
		return false;
	for (size_t i = 0; i < len; i++) {
		if (i % 3 == 2) {
			if (value[i] != ':' && value[i] != '-')
				return false;
		} else if (!g_ascii_isxdigit(value[i])) {
			return false;
		}
	}
	return true;
}

static bool valid_address(const char *value)
{
	if (!value || strlen(value) != 17)
		return false;
	for (size_t i = 0; i < 17; i++) {
		if (i % 3 == 2) {
			if (value[i] != ':')
				return false;
		} else if (!g_ascii_isxdigit(value[i])) {
			return false;
		}
	}
	return true;
}

static bool has_human_name(const char *name)
{
	const char *label = name ? name : "";
	while (*label && g_ascii_isspace(*label))
		label++;
	if (!*label)
		return false;
	return !is_uuid_like(label) && !is_address_like(label);
}

static const char *device_label(const struct bt_device *dev)
{
	if (!dev)
		return "";
	return dev->name[0] ? dev->name : "";
}

static int cmp_device_label(gconstpointer a, gconstpointer b)
{
	const struct bt_device *const *da = a;
	const struct bt_device *const *db = b;
	return g_ascii_strcasecmp(device_label(*da), device_label(*db));
}

static const char *bluetooth_icon(bool present, bool on, bool has_connected)
{
	if (!present)
		return "";
	if (!on)
		return BLUETOOTH_GLYPH_OFF;
	if (has_connected)
		return BLUETOOTH_GLYPH_CONNECTED;
	return BLUETOOTH_GLYPH_ON;
}

static const char *hero_status_text(bool present, bool on, size_t phrase_index)
{
	if (!present)
		return "No adapter";
	if (!on)
		return "Turned Off";
	return phrases[phrase_index % G_N_ELEMENTS(phrases)];
}

static const char *section_for_device(const struct bt_device *dev)
{
	if (!dev)
		return "";
	if (dev->connected)
		return "connected";
	if (dev->paired || dev->trusted)
		return "known";
	return "discovered";
}

static const char *scroll_section_title(const char *section, bool first_of_section)
{
	if (!first_of_section)
		return "";
	if (!strcmp(section, "known"))
		return "PAIRED";
	if (!strcmp(section, "discovered"))
		return "AVAILABLE";
	return "";
}

static bool forget_available(const char *section)
{
	return section && (!strcmp(section, "known") || !strcmp(section, "connected"));
}

static char *device_status_text(const struct bt_device *dev, const char *section)
{
	if (!dev)
		return g_strdup("");
	if (!strcmp(dev->pending, "forgetting"))
		return g_strdup("Forgetting…");
	if (!strcmp(dev->pending, "disconnecting"))
		return g_strdup("Disconnecting…");
	if (dev->connected) {
		if (dev->battery_available)
			return g_strdup_printf("%d%%", dev->battery_percent);
		return g_strdup(section && !strcmp(section, "connected") ? "" : "Connected");
	}
	if (!strcmp(dev->pending, "connecting"))
		return g_strdup("Connecting…");
	return g_strdup("");
}

static void normalize_address(const char *in, char *out, size_t out_n)
{
	size_t j = 0;
	for (size_t i = 0; in && in[i] && j + 1 < out_n; i++) {
		if (g_ascii_isxdigit(in[i]))
			out[j++] = (char)g_ascii_tolower(in[i]);
	}
	out[j] = '\0';
}

static bool address_in_text(const char *haystack, const char *address)
{
	char want[32];
	char have[512];
	normalize_address(address, want, sizeof(want));
	normalize_address(haystack, have, sizeof(have));
	return want[0] && strstr(have, want) != NULL;
}

/* ---------- device list helpers ---------- */

static void free_device(gpointer p)
{
	g_free(p);
}

static void clear_devices(void)
{
	if (devices)
		g_ptr_array_set_size(devices, 0);
}

static struct bt_device *find_device(const char *address)
{
	if (!devices || !address)
		return NULL;
	for (guint i = 0; i < devices->len; i++) {
		struct bt_device *d = g_ptr_array_index(devices, i);
		if (!g_ascii_strcasecmp(d->address, address))
			return d;
	}
	return NULL;
}

static size_t connected_count(void)
{
	size_t n = 0;
	if (!devices)
		return 0;
	for (guint i = 0; i < devices->len; i++) {
		struct bt_device *d = g_ptr_array_index(devices, i);
		if (d->connected && has_human_name(d->name))
			n++;
	}
	return n;
}

static void sync_pending(void)
{
	if (!devices)
		return;
	for (guint i = 0; i < devices->len; i++) {
		struct bt_device *d = g_ptr_array_index(devices, i);
		if (!d->pending[0])
			continue;
		if (!strcmp(d->pending, "connecting") && d->connected)
			d->pending[0] = '\0';
		else if (!strcmp(d->pending, "disconnecting") && !d->connected)
			d->pending[0] = '\0';
		else if (!strcmp(d->pending, "forgetting") && !find_device(d->address))
			d->pending[0] = '\0';
	}
}

static void set_pending(const char *address, const char *action)
{
	struct bt_device *d = find_device(address);
	if (!d)
		return;
	if (action && *action)
		g_strlcpy(d->pending, action, sizeof(d->pending));
	else
		d->pending[0] = '\0';
}

/* ---------- publish ---------- */

static char *build_tooltip(void)
{
	if (!adapter_present)
		return g_strdup_printf("No Bluetooth adapter\n\ntamlinux.bluetooth v%s",
			BLUETOOTH_VERSION);
	if (!powered)
		return g_strdup_printf("Bluetooth off\n\ntamlinux.bluetooth v%s",
			BLUETOOTH_VERSION);
	GString *out = g_string_new("Bluetooth on");
	if (devices) {
		for (guint i = 0; i < devices->len; i++) {
			struct bt_device *d = g_ptr_array_index(devices, i);
			if (!d->connected || !has_human_name(d->name))
				continue;
			g_string_append_printf(out, "\n%s", d->name);
			if (d->battery_available)
				g_string_append_printf(out, " · %d%%", d->battery_percent);
		}
	}
	g_string_append_printf(out, "\n\ntamlinux.bluetooth v%s", BLUETOOTH_VERSION);
	return g_string_free(out, false);
}

static void publish(void)
{
	g_strlcpy(glyph_buf,
		bluetooth_icon(adapter_present, powered, connected_count() > 0),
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
		"DBUS_SESSION_BUS_ADDRESS", NULL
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

/* ---------- parsers ---------- */

static void parse_status_payload(const char *raw)
{
	adapter_present = false;
	powered = false;
	discovering = false;
	adapter_address[0] = '\0';
	GHashTable *pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	if (devices) {
		for (guint i = 0; i < devices->len; i++) {
			struct bt_device *old = g_ptr_array_index(devices, i);
			if (old->pending[0])
				g_hash_table_insert(pending, g_strdup(old->address),
					g_strdup(old->pending));
		}
	}
	clear_devices();
	if (!devices)
		devices = g_ptr_array_new_with_free_func(free_device);

	g_auto(GStrv) lines = g_strsplit(raw ? raw : "", "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		const char *line = lines[i];
		if (!*line)
			continue;
		g_auto(GStrv) parts = g_strsplit(line, "\t", 8);
		if (!parts[0])
			continue;
		if (!strcmp(parts[0], "ADAPTER")) {
			if (parts[1] && *parts[1]) {
				adapter_present = true;
				g_strlcpy(adapter_address, parts[1], sizeof(adapter_address));
			}
			if (parts[2])
				powered = g_ascii_strcasecmp(parts[2], "yes") == 0;
			if (parts[3])
				discovering = g_ascii_strcasecmp(parts[3], "yes") == 0;
			continue;
		}
		if (strcmp(parts[0], "DEVICE") != 0 || !parts[1] || !valid_address(parts[1]))
			continue;
		struct bt_device *dev = g_new0(struct bt_device, 1);
		g_strlcpy(dev->address, parts[1], sizeof(dev->address));
		if (parts[2])
			g_strlcpy(dev->name, parts[2], sizeof(dev->name));
		if (parts[3])
			dev->connected = g_ascii_strcasecmp(parts[3], "yes") == 0;
		if (parts[4])
			dev->paired = g_ascii_strcasecmp(parts[4], "yes") == 0;
		if (parts[5])
			dev->trusted = g_ascii_strcasecmp(parts[5], "yes") == 0;
		if (parts[6] && *parts[6] && strcmp(parts[6], "-") != 0) {
			dev->battery_available = true;
			dev->battery_percent = (int)strtol(parts[6], NULL, 10);
		}
		const char *was = g_hash_table_lookup(pending, dev->address);
		if (was)
			g_strlcpy(dev->pending, was, sizeof(dev->pending));
		g_ptr_array_add(devices, dev);
	}
	g_hash_table_unref(pending);
	g_ptr_array_sort(devices, cmp_device_label);
	sync_pending();
}

static bool load_fixture(void)
{
	const char *path = g_getenv("TAMLINUX_BLUETOOTH_FIXTURE");
	if (!path || !*path)
		return false;
	json_object *doc = dock_json_read_file(path, OUTPUT_LIMIT, json_type_object, NULL);
	if (!doc)
		return false;
	adapter_present = json_object_get_boolean(dock_json_member(doc, "adapter_present"));
	json_object *ap = dock_json_member(doc, "adapter_present");
	if (!ap && dock_json_member(doc, "adapter"))
		adapter_present = true;
	powered = json_object_get_boolean(dock_json_member(doc, "powered"));
	discovering = json_object_get_boolean(dock_json_member(doc, "discovering"));
	g_strlcpy(adapter_address, dock_json_str(doc, "adapter", ""), sizeof(adapter_address));
	if (adapter_address[0])
		adapter_present = true;
	clear_devices();
	if (!devices)
		devices = g_ptr_array_new_with_free_func(free_device);
	json_object *list = dock_json_member(doc, "devices");
	if (json_object_is_type(list, json_type_array)) {
		size_t n = json_object_array_length(list);
		for (size_t i = 0; i < n && i < DEVICE_LIMIT; i++) {
			json_object *row = json_object_array_get_idx(list, i);
			if (!json_object_is_type(row, json_type_object))
				continue;
			const char *addr = dock_json_str(row, "address", "");
			if (!valid_address(addr))
				continue;
			struct bt_device *dev = g_new0(struct bt_device, 1);
			g_strlcpy(dev->address, addr, sizeof(dev->address));
			g_strlcpy(dev->name, dock_json_str(row, "name", ""), sizeof(dev->name));
			dev->connected = json_object_get_boolean(dock_json_member(row, "connected"));
			dev->paired = json_object_get_boolean(dock_json_member(row, "paired"));
			dev->trusted = json_object_get_boolean(dock_json_member(row, "trusted"));
			json_object *bat = dock_json_member(row, "battery");
			if (bat && (json_object_is_type(bat, json_type_int) ||
				    json_object_is_type(bat, json_type_double))) {
				dev->battery_available = true;
				dev->battery_percent = (int)json_object_get_double(bat);
			}
			g_ptr_array_add(devices, dev);
		}
		g_ptr_array_sort(devices, cmp_device_label);
	}
	json_object_put(doc);
	publish();
	return true;
}

/* ---------- live helpers ---------- */

static const char *status_script =
	"ctrl=$(timeout 2s bluetoothctl list 2>/dev/null | awk 'NR==1{print $2}'); "
	"if [ -z \"$ctrl\" ]; then echo 'ADAPTER'; exit 0; fi; "
	"info=$(timeout 2s bluetoothctl show \"$ctrl\" 2>/dev/null); "
	"powered=$(printf '%s\\n' \"$info\" | awk '/Powered:/{print tolower($2); exit}'); "
	"disc=$(printf '%s\\n' \"$info\" | awk '/Discovering:/{print tolower($2); exit}'); "
	"printf 'ADAPTER\\t%s\\t%s\\t%s\\n' \"$ctrl\" \"${powered:-no}\" \"${disc:-no}\"; "
	"timeout 2s bluetoothctl devices 2>/dev/null | while read -r _ addr rest; do "
	"  [ -z \"$addr\" ] && continue; "
	"  di=$(timeout 2s bluetoothctl info \"$addr\" 2>/dev/null); "
	"  name=$(printf '%s\\n' \"$di\" | awk -F': ' '/^\\tName:/{print substr($0, index($0,$2)); exit}'); "
	"  [ -z \"$name\" ] && name=$(printf '%s\\n' \"$di\" | awk -F': ' '/^\\tAlias:/{print substr($0, index($0,$2)); exit}'); "
	"  [ -z \"$name\" ] && name=$rest; "
	"  connected=$(printf '%s\\n' \"$di\" | awk '/Connected:/{print tolower($2); exit}'); "
	"  paired=$(printf '%s\\n' \"$di\" | awk '/Paired:/{print tolower($2); exit}'); "
	"  trusted=$(printf '%s\\n' \"$di\" | awk '/Trusted:/{print tolower($2); exit}'); "
	"  bat=$(printf '%s\\n' \"$di\" | awk '/Battery Percentage:/{ "
	"    if (match($0, /\\(([0-9]+)\\)/, a)) print a[1]; else print \"-\"; exit }'); "
	"  printf 'DEVICE\\t%s\\t%s\\t%s\\t%s\\t%s\\t%s\\n' \"$addr\" \"$name\" "
	"    \"${connected:-no}\" \"${paired:-no}\" \"${trusted:-no}\" \"${bat:--}\"; "
	"done";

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

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_ACTION);
	bluetooth_refresh();
}

static void scan_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_SCAN);
	poll_status();
}

static void start_discovery(void)
{
	if (offline || !enabled || !adapter_present || !powered)
		return;
	if (open_panel)
		open_panel->owes_discovery_stop = true;
	const char *argv[] = {
		"/bin/sh", "-c",
		"timeout 3s bluetoothctl pairable on >/dev/null 2>&1; "
		"timeout 3s bluetoothctl scan on >/dev/null 2>&1 || true",
		NULL
	};
	start_helper(JOB_SCAN, argv, scan_done, NULL, 5000);
}

static void stop_discovery(void)
{
	if (offline)
		return;
	const char *argv[] = {
		"/bin/sh", "-c",
		"timeout 3s bluetoothctl scan off >/dev/null 2>&1 || true; "
		"timeout 3s bluetoothctl pairable off >/dev/null 2>&1 || true",
		NULL
	};
	start_helper(JOB_SCAN, argv, scan_done, NULL, 5000);
}

static bool status_tick(void *unused)
{
	(void)unused;
	if (!enabled)
		return false;
	if (offline) {
		load_fixture();
		return true;
	}
	poll_status();
	return true;
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline) {
		load_fixture();
		render_panel();
		return true;
	}
	poll_status();
	return true;
}

static bool discovery_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline || !adapter_present || !powered)
		return true;
	if (!discovering)
		start_discovery();
	return true;
}

static bool phrase_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	open_panel->phrase_index++;
	if (open_panel->phrase_label && adapter_present && powered) {
		g_autofree char *phrase = g_strdup(
			phrases[open_panel->phrase_index % G_N_ELEMENTS(phrases)]);
		for (char *p = phrase; *p; p++)
			*p = (char)g_ascii_toupper(*p);
		atom_label_text_set(open_panel->phrase_label, phrase);
	}
	return true;
}

static bool pending_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (devices) {
		for (guint i = 0; i < devices->len; i++) {
			struct bt_device *d = g_ptr_array_index(devices, i);
			d->pending[0] = '\0';
		}
	}
	if (open_panel)
		render_panel();
	return false;
}

/* ---------- audio handoff ---------- */

static void audio_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_AUDIO);
	if (!open_panel || !open_panel->audio_address[0])
		return;
	if (!res || !res->stdout_buf || res->exit_code != 0) {
		open_panel->audio_attempts++;
		return;
	}
	g_autofree char *raw = g_strndup(res->stdout_buf, res->stdout_len);
	g_auto(GStrv) lines = g_strsplit(raw, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		g_auto(GStrv) parts = g_strsplit(lines[i], "\t", 3);
		if (!parts[0] || !parts[1])
			continue;
		bool match = address_in_text(parts[1], open_panel->audio_address);
		if (!match && open_panel->audio_name[0])
			match = g_strrstr(parts[1], open_panel->audio_name) != NULL ||
				(parts[2] && g_strrstr(parts[2], open_panel->audio_name));
		if (!match)
			continue;
		g_autofree char *helper = dock_tam_helper("tam-audio-output-set-default");
		const char *argv[] = {
			helper ? helper : "tam-audio-output-set-default",
			parts[0], parts[1], NULL
		};
		tam_spawn_detached(argv);
		open_panel->audio_address[0] = '\0';
		open_panel->audio_name[0] = '\0';
		if (open_panel->audio_timer) {
			atom_loop_timer_cancel(atom_main_loop(), open_panel->audio_timer);
			open_panel->audio_timer = 0;
		}
		return;
	}
	open_panel->audio_attempts++;
}

static void poll_audio_sink(void)
{
	if (!open_panel || !open_panel->audio_address[0] || offline)
		return;
	static const char *script =
		"pactl list sinks 2>/dev/null | awk '"
		"/^Sink #/{id=$2; sub(/^#/,\"\",id); name=\"\"; desc=\"\"} "
		"/Name:/{name=$2} "
		"/Description:/{desc=substr($0,index($0,$2))} "
		"/device.string|bluez|api.bluez5.address|device.description/{ "
		"  print id \"\\t\" name \"\\t\" desc \" \" $0 "
		"}'";
	const char *argv[] = { "/bin/sh", "-c", script, NULL };
	start_helper(JOB_AUDIO, argv, audio_done, NULL, 4000);
}

static bool audio_tick(void *unused)
{
	(void)unused;
	if (!open_panel || !open_panel->audio_address[0])
		return false;
	if (open_panel->audio_attempts >= AUDIO_RETRY_MAX) {
		open_panel->audio_address[0] = '\0';
		return false;
	}
	poll_audio_sink();
	return true;
}

static void schedule_audio_switch(const struct bt_device *dev)
{
	if (!open_panel || !dev || offline)
		return;
	g_strlcpy(open_panel->audio_address, dev->address, sizeof(open_panel->audio_address));
	g_strlcpy(open_panel->audio_name, device_label(dev), sizeof(open_panel->audio_name));
	open_panel->audio_attempts = 0;
	if (open_panel->audio_timer)
		atom_loop_timer_cancel(atom_main_loop(), open_panel->audio_timer);
	open_panel->audio_timer = atom_loop_timer(atom_main_loop(), AUDIO_RETRY_MS,
		audio_tick, NULL);
	poll_audio_sink();
}

/* ---------- actions ---------- */

static void free_addr(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static void run_power(const char *on_off)
{
	if (offline) {
		if (adapter_present) {
			powered = !strcmp(on_off, "on");
			if (!powered)
				discovering = false;
			publish();
			if (open_panel)
				render_panel();
		}
		return;
	}
	g_autofree char *helper = dock_tam_helper("tam-bluetooth-power");
	const char *argv[] = { helper ? helper : "tam-bluetooth-power", on_off, NULL };
	start_helper(JOB_ACTION, argv, action_done, NULL, 8000);
}

void bluetooth_toggle_power(void)
{
	if (!adapter_present)
		return;
	run_power(powered ? "off" : "on");
}

static void toggle_power_clicked(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	bluetooth_toggle_power();
}

static void run_device_action(const char *action, const char *address, const char *pending)
{
	if (!valid_address(address))
		return;
	set_pending(address, pending);
	if (open_panel) {
		if (open_panel->pending_timer)
			atom_loop_timer_cancel(atom_main_loop(), open_panel->pending_timer);
		open_panel->pending_timer = atom_loop_timer(atom_main_loop(), PENDING_TIMEOUT_MS,
			pending_tick, NULL);
		render_panel();
	}
	if (offline) {
		struct bt_device *d = find_device(address);
		if (d) {
			if (!strcmp(action, "disconnect"))
				d->connected = false;
			else if (!strcmp(action, "connect") || !strcmp(action, "pair"))
				d->connected = true;
			else if (!strcmp(action, "forget")) {
				for (guint i = 0; devices && i < devices->len; i++) {
					struct bt_device *x = g_ptr_array_index(devices, i);
					if (!g_ascii_strcasecmp(x->address, address)) {
						g_ptr_array_remove_index(devices, i);
						break;
					}
				}
			}
			d = find_device(address);
			if (d)
				d->pending[0] = '\0';
		}
		publish();
		if (open_panel)
			render_panel();
		return;
	}
	g_autofree char *helper = dock_tam_helper("tam-bluetooth-device");
	const char *argv[] = {
		helper ? helper : "tam-bluetooth-device", action, address, NULL
	};
	start_helper(JOB_ACTION, argv, action_done, NULL, 25000);
	if ((!strcmp(action, "connect") || !strcmp(action, "pair")) && open_panel) {
		struct bt_device *d = find_device(address);
		if (d)
			schedule_audio_switch(d);
	}
}

static void device_activate(atom_widget *button, void *data)
{
	(void)button;
	char *address = data;
	struct bt_device *d = find_device(address);
	if (!d || d->pending[0])
		return;
	const char *section = section_for_device(d);
	if (!strcmp(section, "connected"))
		run_device_action("disconnect", address, "disconnecting");
	else if (!strcmp(section, "discovered"))
		run_device_action("pair", address, "connecting");
	else
		run_device_action("connect", address, "connecting");
}

static void device_forget(atom_widget *button, void *data)
{
	(void)button;
	char *address = data;
	struct bt_device *d = find_device(address);
	if (!d || d->pending[0])
		return;
	run_device_action("forget", address, "forgetting");
}

/* ---------- panel ---------- */

static void add_device_row(atom_widget *col, struct bt_device *dev, const char *section)
{
	if (!has_human_name(dev->name))
		return;
	atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
	if (!row)
		return;
	atom_box_padding_set(row, 0);
	atom_box_spacing_set(row, 8);
	atom_widget *text = atom_box_add(row, ATOM_VERTICAL);
	atom_expand(text, 1, 0);
	atom_box_padding_set(text, 0);
	atom_box_spacing_set(text, 1);
	char *addr = g_strdup(dev->address);
	atom_widget *name = dock_button_add(text, device_label(dev), device_activate, addr);
	if (name) {
		atom_style(name, dev->connected ? "accent" : "flat");
		atom_on(name, ATOM_DESTROY, free_addr, addr);
		const char *tip = dev->connected ? "Disconnect" :
			(!strcmp(section, "discovered") ? "Pair" : "Connect");
		atom_tooltip_set(name, tip);
	} else {
		g_free(addr);
	}
	g_autofree char *status = device_status_text(dev, section);
	if (status && *status) {
		atom_widget *sl = atom_label_add(text, status);
		atom_style(sl, "muted");
	}
	if (forget_available(section)) {
		char *forget_addr = g_strdup(dev->address);
		atom_widget *fg = dock_button_add(row, "\xf3\xb0\x85\x99", device_forget, forget_addr);
		if (fg) {
			atom_tooltip_set(fg, "Forget device");
			atom_on(fg, ATOM_DESTROY, free_addr, forget_addr);
		} else {
			g_free(forget_addr);
		}
	}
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

	/* Hero */
	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	const char *icon = bluetooth_icon(adapter_present, powered, connected_count() > 0);
	atom_widget *icon_l = atom_label_add(hero, icon && *icon ? icon : BLUETOOTH_GLYPH_OFF);
	atom_style(icon_l, powered ? "title" : "muted");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	atom_widget *title = atom_label_add(hero_text, "Bluetooth");
	atom_style(title, "title");
	g_autofree char *meta = g_strdup(hero_status_text(adapter_present, powered,
		open_panel->phrase_index));
	for (char *p = meta; *p; p++)
		*p = (char)g_ascii_toupper(*p);
	open_panel->phrase_label = atom_label_add(hero_text, meta);
	atom_style(open_panel->phrase_label, "muted");
	if (adapter_present) {
		atom_widget *tog = dock_button_add(hero,
			powered ? "Bluetooth on" : "Bluetooth off",
			toggle_power_clicked, NULL);
		if (tog)
			atom_tooltip_set(tog, powered ? "Turn Bluetooth off" : "Turn Bluetooth on");
	}

	atom_separator_add(col);

	bool any = false;
	if (devices) {
		/* Connected */
		bool showed_connected = false;
		for (guint i = 0; i < devices->len; i++) {
			struct bt_device *d = g_ptr_array_index(devices, i);
			if (!d->connected || !has_human_name(d->name))
				continue;
			if (!showed_connected) {
				atom_widget *h = atom_label_add(col, "CONNECTED");
				atom_style(h, "heading");
				showed_connected = true;
				any = true;
			}
			add_device_row(col, d, "connected");
		}
		if (showed_connected)
			atom_separator_add(col);

		/* Known then discovered (discovered only while scanning) */
		bool showed_known = false;
		bool showed_disc = false;
		for (guint i = 0; i < devices->len; i++) {
			struct bt_device *d = g_ptr_array_index(devices, i);
			if (d->connected || !has_human_name(d->name))
				continue;
			const char *sec = section_for_device(d);
			if (!strcmp(sec, "discovered") && !discovering)
				continue;
			if (!strcmp(sec, "known") && !showed_known) {
				atom_widget *h = atom_label_add(col,
					scroll_section_title("known", true));
				atom_style(h, "heading");
				showed_known = true;
				any = true;
			} else if (!strcmp(sec, "discovered") && !showed_disc) {
				if (showed_known)
					atom_separator_add(col);
				atom_widget *h = atom_label_add(col,
					scroll_section_title("discovered", true));
				atom_style(h, "heading");
				showed_disc = true;
				any = true;
			}
			add_device_row(col, d, sec);
		}
	}

	if (!any) {
		const char *empty = !adapter_present ? "No Bluetooth adapter" :
			!powered ? "Turn Bluetooth on to scan" :
			"Scanning for devices…";
		atom_widget *msg = atom_label_add(col, empty);
		atom_style(msg, "muted");
	}

	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.bluetooth v" BLUETOOTH_VERSION);
	atom_style(ver, "muted");
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->poll_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->poll_timer);
	if (view->phrase_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->phrase_timer);
	if (view->discovery_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->discovery_timer);
	if (view->pending_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->pending_timer);
	if (view->audio_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->audio_timer);
	bool owe = view->owes_discovery_stop;
	if (open_panel == view)
		open_panel = NULL;
	g_free(view);
	if (owe && !offline) {
		/* Bound stop attempts: scan off + pairable off a few times. */
		stop_discovery();
	}
}

bool bluetooth_panel(atom_widget *parent, void (*close_cb)(void))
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
		if (adapter_present && powered)
			start_discovery();
	}
	render_panel();
	view->poll_timer = atom_loop_timer(atom_main_loop(), PANEL_POLL_MS, panel_tick, NULL);
	view->phrase_timer = atom_loop_timer(atom_main_loop(), PHRASE_MS, phrase_tick, NULL);
	view->discovery_timer = atom_loop_timer(atom_main_loop(), DISCOVERY_RETRY_MS,
		discovery_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void bluetooth_refresh(void)
{
	if (offline)
		load_fixture();
	else
		poll_status();
	if (open_panel)
		render_panel();
}

bool bluetooth_visible(void)
{
	return adapter_present;
}

const char *bluetooth_label(void)
{
	if (!adapter_present)
		return "";
	if (!glyph_buf[0])
		g_strlcpy(glyph_buf, BLUETOOTH_GLYPH_OFF, sizeof(glyph_buf));
	return glyph_buf;
}

const char *bluetooth_tooltip(void)
{
	return tooltip ? tooltip :
		"No Bluetooth adapter\n\ntamlinux.bluetooth v" BLUETOOTH_VERSION;
}

void bluetooth_update(json_object *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = g_strcmp0(g_getenv("TAMLINUX_BLUETOOTH_OFFLINE"), "1") == 0;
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
			poll_status();
			if (!status_timer && atom_main_loop())
				status_timer = atom_loop_timer(atom_main_loop(), STATUS_POLL_MS,
					status_tick, NULL);
		}
	}
}

void bluetooth_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = g_strcmp0(g_getenv("TAMLINUX_BLUETOOTH_OFFLINE"), "1") == 0;
	spawn_count_env = g_strdup(g_getenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT"));
	adapter_present = false;
	powered = false;
	discovering = false;
	adapter_address[0] = '\0';
	g_strlcpy(glyph_buf, "", sizeof(glyph_buf));
	if (!devices)
		devices = g_ptr_array_new_with_free_func(free_device);
	if (offline)
		load_fixture();
	else
		publish();
}

void bluetooth_stop(void)
{
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	for (int i = 0; i <= JOB_LAST; i++)
		clear_job(i);
	g_clear_pointer(&devices, g_ptr_array_unref);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&spawn_count_env, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	adapter_present = false;
	powered = false;
	discovering = false;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "bluetooth-widget.h"
#include "dock-util.h"
#include "dock-data.h"
#include <sys/param.h>
#include "dock-bus.h"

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
	JOB_ACTION,
	JOB_AUDIO,
	JOB_LAST = JOB_AUDIO
};

struct bt_device {
	char address[32];
	char path[256];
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
static dock_list *devices;
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_LAST + 1];
static int status_timer;
static char *spawn_count_env;
static struct dock_bus bluez;
static char *bluez_owner;
static char adapter_path[256];
static bool pairable, snapshot_dirty;
static tam_dbus_id_t snapshot, changes, objects, device_call, scan_call;
static char target_path[256], target_address[32], scan_adapter[256];
static bool scan_wanted, scan_started, changed_pairable;

#define BLUEZ_ADAPTER "org.bluez.Adapter1"
#define BLUEZ_DEVICE "org.bluez.Device1"
#define BLUEZ_BATTERY "org.bluez.Battery1"
#define OBJECT_MANAGER "org.freedesktop.DBus.ObjectManager"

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
			} else if (!ascii_hex(c)) {
				return false;
			}
		}
		return true;
	}
	if (len == 32) {
		for (size_t i = 0; i < len; i++)
			if (!ascii_hex(value[i]))
				return false;
		return true;
	}
	if (len >= 6 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
		for (size_t i = 2; i < len; i++)
			if (!ascii_hex(value[i]))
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
		} else if (!ascii_hex(value[i])) {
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
		} else if (!ascii_hex(value[i])) {
			return false;
		}
	}
	return true;
}

static bool has_human_name(const char *name)
{
	const char *label = name ? name : "";
	while (*label && ascii_space(*label))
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

static int cmp_device_label(const void * a, const void * b)
{
	const struct bt_device *const *da = a;
	const struct bt_device *const *db = b;
	return dock_ascii_compare(device_label(*da), device_label(*db));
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
	return phrases[phrase_index % TAM_ARRAY_LEN(phrases)];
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
		return dock_duplicate("");
	if (!strcmp(dev->pending, "forgetting"))
		return dock_duplicate("Forgetting…");
	if (!strcmp(dev->pending, "disconnecting"))
		return dock_duplicate("Disconnecting…");
	if (dev->connected) {
		if (dev->battery_available)
			return dock_format("%d%%", dev->battery_percent);
		return dock_duplicate(section && !strcmp(section, "connected") ? "" : "Connected");
	}
	if (!strcmp(dev->pending, "connecting"))
		return dock_duplicate("Connecting…");
	return dock_duplicate("");
}

static void normalize_address(const char *in, char *out, size_t out_n)
{
	size_t j = 0;
	for (size_t i = 0; in && in[i] && j + 1 < out_n; i++) {
		if (ascii_hex(in[i]))
			out[j++] = (char)ascii_lower(in[i]);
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

static void free_device(void * p)
{
	free(p);
}

static void clear_devices(void)
{
	if (devices)
		dock_list_trim(devices, 0);
}

static struct bt_device *find_device(const char *address)
{
	if (!devices || !address)
		return NULL;
	for (size_t i = 0; i < devices->len; i++) {
		struct bt_device *d = (devices)->data[i];
		if (!dock_ascii_compare(d->address, address))
			return d;
	}
	return NULL;
}

static size_t connected_count(void)
{
	size_t n = 0;
	if (!devices)
		return 0;
	for (size_t i = 0; i < devices->len; i++) {
		struct bt_device *d = (devices)->data[i];
		if (d->connected && has_human_name(d->name))
			n++;
	}
	return n;
}

static void sync_pending(void)
{
	if (!devices)
		return;
	for (size_t i = 0; i < devices->len; i++) {
		struct bt_device *d = (devices)->data[i];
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
		dock_copy(d->pending, action, sizeof(d->pending));
	else
		d->pending[0] = '\0';
}

/* ---------- publish ---------- */

static char *build_tooltip(void)
{
	if (!adapter_present)
		return dock_format("No Bluetooth adapter\n\ntamlinux.bluetooth v%s",
			BLUETOOTH_VERSION);
	if (!powered)
		return dock_format("Bluetooth off\n\ntamlinux.bluetooth v%s",
			BLUETOOTH_VERSION);
	dock_text *out = dock_text_new("Bluetooth on");
	if (devices) {
		for (size_t i = 0; i < devices->len; i++) {
			struct bt_device *d = (devices)->data[i];
			if (!d->connected || !has_human_name(d->name))
				continue;
			dock_text_printf(out, "\n%s", d->name);
			if (d->battery_available)
				dock_text_printf(out, " · %d%%", d->battery_percent);
		}
	}
	dock_text_printf(out, "\n\ntamlinux.bluetooth v%s", BLUETOOTH_VERSION);
	return dock_text_take(out);
}

static void publish(void)
{
	dock_copy(glyph_buf,
		bluetooth_icon(adapter_present, powered, connected_count() > 0),
		sizeof(glyph_buf));
	free(tooltip);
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
	const char *cur = getenv(spawn_count_env);
	int n = cur ? atoi(cur) : 0;
	DOCK_OWNED(char) *next = dock_format("%d", n + 1);
	setenv(spawn_count_env, next, true);
}

static void clear_job(enum job_kind kind)
{
	DOCK_CLEAR(&jobs[kind], tam_exec_finish);
}

static void render_panel(void);

static bool start_helper(enum job_kind kind, const char *const argv_tail[],
	tam_exec_done_fn done, void *data, int timeout_ms)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	DOCK_OWNED(string_list) env = closed_env_argv();
	dock_list *argv = dock_list_new(NULL);
	for (size_t i = 0; env[i]; i++)
		dock_list_add(argv, env[i]);
	for (size_t i = 0; argv_tail[i]; i++)
		dock_list_add(argv, (char *)argv_tail[i]);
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

/* ---------- parsers ---------- */

static bool load_fixture(void)
{
	const char *path = getenv("TAMLINUX_BLUETOOTH_FIXTURE");
	if (!path || !*path)
		return false;
	dock_json *doc = dock_json_read_file(path, OUTPUT_LIMIT, DOCK_JSON_OBJECT, NULL);
	if (!doc)
		return false;
	adapter_present = dock_json_get_boolean(dock_json_member(doc, "adapter_present"));
	dock_json *ap = dock_json_member(doc, "adapter_present");
	if (!ap && dock_json_member(doc, "adapter"))
		adapter_present = true;
	powered = dock_json_get_boolean(dock_json_member(doc, "powered"));
	discovering = dock_json_get_boolean(dock_json_member(doc, "discovering"));
	dock_copy(adapter_address, dock_json_str(doc, "adapter", ""), sizeof(adapter_address));
	if (adapter_address[0])
		adapter_present = true;
	clear_devices();
	if (!devices)
		devices = dock_list_new(free_device);
	dock_json *list = dock_json_member(doc, "devices");
	if (dock_json_is_type(list, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(list);
		for (size_t i = 0; i < n && i < DEVICE_LIMIT; i++) {
			dock_json *row = dock_json_array_get_idx(list, i);
			if (!dock_json_is_type(row, DOCK_JSON_OBJECT))
				continue;
			const char *addr = dock_json_str(row, "address", "");
			if (!valid_address(addr))
				continue;
			struct bt_device *dev = calloc(1, sizeof(struct bt_device));
			dock_copy(dev->address, addr, sizeof(dev->address));
			dock_copy(dev->name, dock_json_str(row, "name", ""), sizeof(dev->name));
			dev->connected = dock_json_get_boolean(dock_json_member(row, "connected"));
			dev->paired = dock_json_get_boolean(dock_json_member(row, "paired"));
			dev->trusted = dock_json_get_boolean(dock_json_member(row, "trusted"));
			dock_json *bat = dock_json_member(row, "battery");
			if (bat && (dock_json_is_type(bat, DOCK_JSON_INT) ||
				    dock_json_is_type(bat, DOCK_JSON_DOUBLE))) {
				dev->battery_available = true;
				dev->battery_percent = (int)dock_json_get_double(bat);
			}
			dock_list_add(devices, dev);
		}
		dock_list_sort(devices, cmp_device_label);
	}
	dock_json_put(doc);
	publish();
	return true;
}

/* ---------- live helpers ---------- */

static void poll_status(void);

static bool interface_props(DBusMessageIter interfaces, const char *name,
	DBusMessageIter *props)
{
	DBusMessageIter entry;
	for (; dock_bus_child(&interfaces, DBUS_TYPE_DICT_ENTRY, &entry);
	     dbus_message_iter_next(&interfaces)) {
		const char *iface = dock_bus_string(&entry);
		if (iface && !strcmp(iface, name) && dbus_message_iter_next(&entry))
			return dock_bus_child(&entry, DBUS_TYPE_ARRAY, props);
	}
	return false;
}

static const char *bluez_string(DBusMessageIter props, const char *name)
{
	DBusMessageIter value;
	const char *text = dock_bus_dict(props, name, &value) ? dock_bus_string(&value) : NULL;
	return text ? text : "";
}

static void status_reply(enum tam_dbus_status result, DBusMessage *message, void *data)
{
	(void)data;
	snapshot = 0;
	DBusMessageIter args, rows, row, interfaces, props;
	if (result != TAM_DBUS_OK || !dbus_message_iter_init(message, &args) ||
	    !dock_bus_child(&args, DBUS_TYPE_ARRAY, &rows))
		goto finish;
	const char *selected = NULL;
	bool selected_on = false;
	for (DBusMessageIter iter = rows; dock_bus_child(&iter, DBUS_TYPE_DICT_ENTRY, &row);
	     dbus_message_iter_next(&iter)) {
		const char *path = dock_bus_string(&row);
		if (!path || strlen(path) >= sizeof adapter_path || !dbus_message_iter_next(&row) ||
		    !dock_bus_child(&row, DBUS_TYPE_ARRAY, &interfaces) ||
		    !interface_props(interfaces, BLUEZ_ADAPTER, &props))
			continue;
		bool on = dock_bus_property(props, "Powered", false);
		if (selected && (selected_on != on ? selected_on : strcmp(path, selected) >= 0))
			continue;
		selected = path;
		selected_on = on;
		discovering = dock_bus_property(props, "Discovering", false);
		pairable = dock_bus_property(props, "Pairable", false);
		dock_copy(adapter_address, bluez_string(props, "Address"), sizeof adapter_address);
	}
	adapter_present = selected != NULL;
	powered = selected_on;
	dock_copy(adapter_path, selected ? selected : "", sizeof adapter_path);
	if (!selected) {
		adapter_address[0] = 0;
		discovering = pairable = false;
	}
	dock_list *next = dock_list_new(free_device);
	for (; selected && next->len < DEVICE_LIMIT && dock_bus_child(&rows, DBUS_TYPE_DICT_ENTRY, &row);
	     dbus_message_iter_next(&rows)) {
		const char *path = dock_bus_string(&row);
		if (!path || strlen(path) >= sizeof ((struct bt_device *)0)->path ||
		    !dbus_message_iter_next(&row) || !dock_bus_child(&row, DBUS_TYPE_ARRAY, &interfaces) ||
		    !interface_props(interfaces, BLUEZ_DEVICE, &props) ||
		    strcmp(bluez_string(props, "Adapter"), selected))
			continue;
		const char *address = bluez_string(props, "Address");
		if (!valid_address(address))
			continue;
		struct bt_device *device = calloc(1, sizeof(struct bt_device));
		dock_copy(device->address, address, sizeof device->address);
		dock_copy(device->path, path, sizeof device->path);
		dock_copy(device->name, bluez_string(props, "Alias"), sizeof device->name);
		if (!device->name[0])
			dock_copy(device->name, bluez_string(props, "Name"), sizeof device->name);
		device->connected = dock_bus_property(props, "Connected", false);
		device->paired = dock_bus_property(props, "Paired", false);
		device->trusted = dock_bus_property(props, "Trusted", false);
		DBusMessageIter value;
		if (interface_props(interfaces, BLUEZ_BATTERY, &props) &&
		    dock_bus_dict(props, "Percentage", &value) &&
		    dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_BYTE) {
			unsigned char percent;
			dbus_message_iter_get_basic(&value, &percent);
			device->battery_available = percent <= 100;
			device->battery_percent = percent;
		}
		const struct bt_device *old = find_device(address);
		if (old)
			dock_copy(device->pending, old->pending, sizeof device->pending);
		dock_list_add(next, device);
	}
	DOCK_CLEAR(&devices, dock_list_free);
	devices = next;
	dock_list_sort(devices, cmp_device_label);
	sync_pending();
	publish();
	if (open_panel)
		render_panel();
finish:
	if (snapshot_dirty)
		poll_status();
}

static void poll_status(void)
{
	if (offline || !enabled || !bluez_owner)
		return;
	if (snapshot) {
		snapshot_dirty = true;
		return;
	}
	snapshot_dirty = false;
	snapshot = dock_bus_send(bluez.bus, dbus_message_new_method_call(bluez_owner,
		"/", OBJECT_MANAGER, "GetManagedObjects"), bluez_owner,
		"a{oa{sa{sv}}}", 3000, status_reply, NULL);
}

static void bluez_changed(DBusMessage *message, void *data)
{
	(void)data;
	if (!dbus_message_has_interface(message, OBJECT_MANAGER) ||
	    dbus_message_has_member(message, "InterfacesAdded") ||
	    dbus_message_has_member(message, "InterfacesRemoved"))
		poll_status();
}

static void on_bluez_owner(const char *owner, void *data)
{
	(void)data;
	tam_dbus_cancel(bluez.bus, snapshot);
	tam_dbus_cancel(bluez.bus, changes);
	tam_dbus_cancel(bluez.bus, objects);
	tam_dbus_cancel(bluez.bus, device_call);
	tam_dbus_cancel(bluez.bus, scan_call);
	snapshot = changes = objects = device_call = scan_call = 0;
	scan_started = changed_pairable = false;
	scan_adapter[0] = adapter_path[0] = adapter_address[0] = 0;
	adapter_present = powered = discovering = pairable = false;
	clear_devices();
	free(bluez_owner);
	bluez_owner = *owner ? strdup(owner) : NULL;
	if (bluez_owner) {
		changes = tam_dbus_subscribe(bluez.bus, bluez_owner, NULL,
			DOCK_PROPERTIES, "PropertiesChanged", NULL, bluez_changed, NULL);
		objects = tam_dbus_subscribe(bluez.bus, bluez_owner, "/", OBJECT_MANAGER,
			NULL, NULL, bluez_changed, NULL);
		poll_status();
	}
	publish();
	if (open_panel)
		render_panel();
}

static void action_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	clear_job(JOB_ACTION);
	bluetooth_refresh();
}

enum discovery_step { SET_PAIRABLE, START_SCAN, STOP_SCAN, RESTORE_PAIRABLE };

static void reconcile_discovery(void);

static void discovery_reply(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	(void)reply;
	enum discovery_step step = (enum discovery_step)(intptr_t)data;
	scan_call = 0;
	if (result == TAM_DBUS_DISCONNECTED)
		return;
	if (step == SET_PAIRABLE && result != TAM_DBUS_OK && result != TAM_DBUS_TIMEOUT)
		changed_pairable = false;
	if (step == START_SCAN && result != TAM_DBUS_OK && result != TAM_DBUS_TIMEOUT)
		scan_started = false;
	poll_status();
	/* A timeout may have taken effect remotely. The cleanup path handles
	 * either outcome, and the panel timer bounds retries on a failed start. */
	if (!scan_wanted || (step == SET_PAIRABLE && changed_pairable))
		reconcile_discovery();
}

static void reconcile_discovery(void)
{
	if (scan_call || !bluez_owner)
		return;
	DBusMessage *call = NULL;
	enum discovery_step step;
	if (scan_wanted) {
		if (!powered || scan_started || !adapter_path[0])
			return;
		if (!scan_adapter[0])
			dock_copy(scan_adapter, adapter_path, sizeof scan_adapter);
		if (!pairable && !changed_pairable) {
			dbus_bool_t yes = TRUE;
			step = SET_PAIRABLE;
			call = dock_bus_set(bluez_owner, scan_adapter, BLUEZ_ADAPTER,
				"Pairable", "b", &yes);
		} else {
			step = START_SCAN;
			call = dbus_message_new_method_call(bluez_owner, scan_adapter,
				BLUEZ_ADAPTER, "StartDiscovery");
		}
	} else if (scan_started) {
		step = STOP_SCAN;
		scan_started = false;
		call = dbus_message_new_method_call(bluez_owner, scan_adapter,
			BLUEZ_ADAPTER, "StopDiscovery");
	} else if (changed_pairable) {
		step = RESTORE_PAIRABLE;
		changed_pairable = false;
		dbus_bool_t no = FALSE;
		call = dock_bus_set(bluez_owner, scan_adapter, BLUEZ_ADAPTER,
			"Pairable", "b", &no);
	} else {
		scan_adapter[0] = 0;
		return;
	}
	scan_call = dock_bus_send(bluez.bus, call, bluez_owner, "", 3000,
		discovery_reply, (void *)(intptr_t)step);
	if (scan_call && step == SET_PAIRABLE)
		changed_pairable = true;
	if (scan_call && step == START_SCAN)
		scan_started = true;
	if (!scan_call && step == STOP_SCAN)
		reconcile_discovery();
}

static void start_discovery(void)
{
	if (offline || !enabled || !open_panel || !adapter_present || !powered)
		return;
	open_panel->owes_discovery_stop = true;
	scan_wanted = true;
	reconcile_discovery();
}

static void stop_discovery(void)
{
	scan_wanted = false;
	reconcile_discovery();
}

static void stop_bluez(void)
{
	if (bluez_owner && changed_pairable && scan_adapter[0]) {
		dbus_bool_t no = FALSE;
		dock_bus_send(bluez.bus, dock_bus_set(bluez_owner, scan_adapter,
			BLUEZ_ADAPTER, "Pairable", "b", &no), bluez_owner, "", 3000, NULL, NULL);
	}
	dock_bus_stop(&bluez);
	free(bluez_owner);
	bluez_owner = NULL;
	snapshot = changes = objects = device_call = scan_call = 0;
	scan_wanted = scan_started = changed_pairable = false;
	scan_adapter[0] = 0;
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
		DOCK_OWNED(char) *phrase = dock_duplicate(
			phrases[open_panel->phrase_index % TAM_ARRAY_LEN(phrases)]);
		for (char *p = phrase; *p; p++)
			*p = (char)ascii_upper(*p);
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
		for (size_t i = 0; i < devices->len; i++) {
			struct bt_device *d = (devices)->data[i];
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
	DOCK_OWNED(char) *raw = strndup(res->stdout_buf, res->stdout_len);
	DOCK_OWNED(string_list) lines = dock_split(raw, "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		DOCK_OWNED(string_list) parts = dock_split(lines[i], "\t", 3);
		if (!parts[0] || !parts[1])
			continue;
		bool match = address_in_text(parts[1], open_panel->audio_address);
		if (!match && open_panel->audio_name[0])
			match = strstr(parts[1], open_panel->audio_name) != NULL ||
				(parts[2] && strstr(parts[2], open_panel->audio_name));
		if (!match)
			continue;
		DOCK_OWNED(char) *helper = dock_tam_helper("tam-audio-output-set-default");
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
	dock_copy(open_panel->audio_address, dev->address, sizeof(open_panel->audio_address));
	dock_copy(open_panel->audio_name, device_label(dev), sizeof(open_panel->audio_name));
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
	free(data);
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
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-bluetooth-power");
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

enum device_step { PAIR, TRUST, CONNECT, DISCONNECT, REMOVE };

static bool send_device(enum device_step step);

static void device_reply(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	enum device_step step = (enum device_step)(intptr_t)data;
	device_call = 0;
	if (result == TAM_DBUS_DISCONNECTED)
		return;
	bool paired = result == TAM_DBUS_OK ||
		(reply && dbus_message_is_error(reply, "org.bluez.Error.AlreadyExists"));
	if (step == PAIR && paired && send_device(TRUST))
		return;
	if (step == TRUST && send_device(CONNECT))
		return;
	set_pending(target_address, NULL);
	poll_status();
	if (open_panel)
		render_panel();
}

static bool send_device(enum device_step step)
{
	if (!bluez_owner)
		return false;
	static const char *const methods[] = { "Pair", NULL, "Connect", "Disconnect", "RemoveDevice" };
	DBusMessage *call;
	const char *path = target_path;
	if (step == TRUST) {
		dbus_bool_t yes = TRUE;
		call = dock_bus_set(bluez_owner, path, BLUEZ_DEVICE, "Trusted", "b", &yes);
	} else if (step == REMOVE) {
		call = dbus_message_new_method_call(bluez_owner, adapter_path, BLUEZ_ADAPTER, methods[step]);
		if (call && !dbus_message_append_args(call, DBUS_TYPE_OBJECT_PATH,
		    &path, DBUS_TYPE_INVALID)) {
			dbus_message_unref(call);
			call = NULL;
		}
	} else {
		call = dbus_message_new_method_call(bluez_owner, path, BLUEZ_DEVICE, methods[step]);
	}
	device_call = dock_bus_send(bluez.bus, call, bluez_owner, "",
		step == PAIR || step == CONNECT ? 20000 : 5000, device_reply, (void *)(intptr_t)step);
	return device_call != 0;
}

static void run_device_action(const char *action, const char *address, const char *pending)
{
	if (!valid_address(address) || (!offline && (device_call || !bluez_owner)))
		return;
	char address_copy[32];
	dock_copy(address_copy, address, sizeof address_copy);
	address = address_copy;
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
				for (size_t i = 0; devices && i < devices->len; i++) {
					struct bt_device *x = (devices)->data[i];
					if (!dock_ascii_compare(x->address, address)) {
						dock_list_remove_at(devices, i);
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
	struct bt_device *device = find_device(address);
	if (!device || !device->path[0])
		return;
	dock_copy(target_path, device->path, sizeof target_path);
	dock_copy(target_address, address, sizeof target_address);
	enum device_step step = !strcmp(action, "pair") ? PAIR :
		!strcmp(action, "connect") ? TRUST :
		!strcmp(action, "disconnect") ? DISCONNECT : REMOVE;
	if (!send_device(step))
		set_pending(address, NULL);
	else if ((step == PAIR || step == TRUST) && open_panel)
		schedule_audio_switch(device);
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
	char *addr = dock_duplicate(dev->address);
	atom_widget *name = dock_button_add(text, device_label(dev), device_activate, addr);
	if (name) {
		atom_style(name, dev->connected ? "accent" : "flat");
		atom_on(name, ATOM_DESTROY, free_addr, addr);
		const char *tip = dev->connected ? "Disconnect" :
			(!strcmp(section, "discovered") ? "Pair" : "Connect");
		atom_tooltip_set(name, tip);
	} else {
		free(addr);
	}
	DOCK_OWNED(char) *status = device_status_text(dev, section);
	if (status && *status) {
		atom_widget *sl = atom_label_add(text, status);
		atom_style(sl, "muted");
	}
	if (forget_available(section)) {
		char *forget_addr = dock_duplicate(dev->address);
		atom_widget *fg = dock_button_add(row, "\xf3\xb0\x85\x99", device_forget, forget_addr);
		if (fg) {
			atom_tooltip_set(fg, "Forget device");
			atom_on(fg, ATOM_DESTROY, free_addr, forget_addr);
		} else {
			free(forget_addr);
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
	DOCK_OWNED(char) *meta = dock_duplicate(hero_status_text(adapter_present, powered,
		open_panel->phrase_index));
	for (char *p = meta; *p; p++)
		*p = (char)ascii_upper(*p);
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
		for (size_t i = 0; i < devices->len; i++) {
			struct bt_device *d = (devices)->data[i];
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
		for (size_t i = 0; i < devices->len; i++) {
			struct bt_device *d = (devices)->data[i];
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
	free(view);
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
		dock_copy(glyph_buf, BLUETOOTH_GLYPH_OFF, sizeof(glyph_buf));
	return glyph_buf;
}

const char *bluetooth_tooltip(void)
{
	return tooltip ? tooltip :
		"No Bluetooth adapter\n\ntamlinux.bluetooth v" BLUETOOTH_VERSION;
}

void bluetooth_update(dock_json *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = dock_strcmp(getenv("TAMLINUX_BLUETOOTH_OFFLINE"), "1") == 0;
	if (!enabled || offline)
		stop_bluez();
	if (!enabled) {
		if (status_timer) {
			atom_loop_timer_cancel(atom_main_loop(), status_timer);
			status_timer = 0;
		}
		for (int i = 0; i <= JOB_LAST; i++)
			clear_job(i);
		return;
	}
	if (enabled && !offline)
		dock_bus_start(&bluez, DBUS_BUS_SYSTEM, "org.bluez", on_bluez_owner, NULL);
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
	offline = dock_strcmp(getenv("TAMLINUX_BLUETOOTH_OFFLINE"), "1") == 0;
	spawn_count_env = dock_duplicate(getenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT"));
	adapter_present = false;
	powered = false;
	discovering = false;
	adapter_address[0] = '\0';
	dock_copy(glyph_buf, "", sizeof(glyph_buf));
	if (!devices)
		devices = dock_list_new(free_device);
	if (offline)
		load_fixture();
	else
		publish();
}

void bluetooth_stop(void)
{
	stop_bluez();
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	for (int i = 0; i <= JOB_LAST; i++)
		clear_job(i);
	DOCK_CLEAR(&devices, dock_list_free);
	DOCK_CLEAR(&tooltip, free);
	DOCK_CLEAR(&spawn_count_env, free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	adapter_present = false;
	powered = false;
	discovering = false;
}

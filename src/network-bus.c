/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "network-bus.h"
#include "dock-bus.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NM "org.freedesktop.NetworkManager"
#define ROOT "/org/freedesktop/NetworkManager"
#define DEVICE NM ".Device"
#define WIRELESS DEVICE ".Wireless"
#define ACCESS_POINT NM ".AccessPoint"
#define SETTINGS NM ".Settings"
#define SETTINGS_PATH ROOT "/Settings"
#define CONNECTION SETTINGS ".Connection"
#define ACTIVE NM ".Connection.Active"
#define WIFI_SETTING "802-11-wireless"
#define SECURITY_SETTING "802-11-wireless-security"
#define QUERY_MS 1500
#define PATH_LIMIT 128

static struct dock_bus nm;
static char *owner;
static void (*publish)(const struct dock_wifi_state *);
static struct dock_wifi_state current, next;
static char paths[PATH_LIMIT][DOCK_NM_PATH];
static char device[DOCK_NM_PATH], next_device[DOCK_NM_PATH];
static char active_ap[DOCK_NM_PATH];
static size_t path_count, path_index;
static unsigned device_rank;
static tam_dbus_id_t signals, query, scan_call, radio_call;
static int scan_timer;
static bool scan_requested, query_dirty;
static int64_t last_scan, scan_baseline;

enum query_step { ROOT_PROPS, DEVICE_PROPS, WIFI_PROPS, AP_PROPS, SETTINGS_LIST, PROFILE_SETTINGS };

static struct {
	tam_dbus_id_t call;
	int timer;
	uint64_t deadline;
		char saved[DOCK_NM_PATH], active[DOCK_NM_PATH];
	void (*done)(bool);
} action;

static void wifi_reply(enum tam_dbus_status, DBusMessage *, void *);
static void start_scan(void);
static void action_finish(bool success);

static bool copy_path(char out[DOCK_NM_PATH], const char *path)
{
	if (!path || *path != '/' || strlen(path) >= DOCK_NM_PATH || !strcmp(path, "/"))
		return false;
	strcpy(out, path);
	return true;
}

static const char *text(DBusMessageIter dict, const char *key)
{
	DBusMessageIter value;
	const char *str = dock_bus_dict(dict, key, &value) ? dock_bus_string(&value) : NULL;
	return str ? str : "";
}

static uint32_t number(DBusMessageIter dict, const char *key, int type)
{
	DBusMessageIter value;
	if (!dock_bus_dict(dict, key, &value) || dbus_message_iter_get_arg_type(&value) != type)
		return 0;
	if (type == DBUS_TYPE_BYTE) {
		uint8_t u;
		dbus_message_iter_get_basic(&value, &u);
		return u;
	}
	uint32_t u;
	dbus_message_iter_get_basic(&value, &u);
	return u;
}

static size_t ssid_bytes(DBusMessageIter dict, const char *key, uint8_t out[32])
{
	DBusMessageIter value, bytes;
	if (!dock_bus_dict(dict, key, &value) ||
	    !dock_bus_child(&value, DBUS_TYPE_ARRAY, &bytes) ||
	    dbus_message_iter_get_arg_type(&bytes) != DBUS_TYPE_BYTE)
		return 0;
	const uint8_t *in;
	int len;
	dbus_message_iter_get_fixed_array(&bytes, &in, &len);
	if (len <= 0 || len > 32)
		return 0;
	memcpy(out, in, (size_t)len);
	return (size_t)len;
}

static void paths_from(DBusMessageIter *value)
{
	DBusMessageIter elements;
	path_count = path_index = 0;
	if (!dock_bus_child(value, DBUS_TYPE_ARRAY, &elements))
		return;
	while (path_count < PATH_LIMIT && dbus_message_iter_get_arg_type(&elements) == DBUS_TYPE_OBJECT_PATH) {
		if (copy_path(paths[path_count], dock_bus_string(&elements)))
			path_count++;
		dbus_message_iter_next(&elements);
	}
}

static bool request(DBusMessage *message, const char *signature, enum query_step step)
{
	query = dock_bus_send(nm.bus, message, owner, signature, QUERY_MS,
		wifi_reply, (void *)(intptr_t)step);
	return query != 0;
}

static void publish_snapshot(void)
{
	bool changed = memcmp(&current, &next, sizeof current) != 0;
	current = next;
	strcpy(device, next_device);
	if (publish && changed)
		publish(&current);
	if (scan_requested && !scan_timer && !scan_call)
		start_scan();
	if (query_dirty)
		network_bus_refresh(false);
}

static bool next_device_call(void)
{
	if (path_index < path_count)
		return request(dock_bus_get(owner, paths[path_index++], DEVICE, NULL),
			"a{sv}", DEVICE_PROPS);
	next.station = next_device[0] != 0;
	if (next.station && next.radio)
		return request(dock_bus_get(owner, next_device, WIRELESS, NULL), "a{sv}", WIFI_PROPS);
	return false;
}

static bool next_ap_call(void)
{
	if (path_index < path_count && next.count < DOCK_WIFI_LIMIT)
		return request(dock_bus_get(owner, paths[path_index++], ACCESS_POINT, NULL),
			"a{sv}", AP_PROPS);
	return request(dbus_message_new_method_call(owner, SETTINGS_PATH, SETTINGS,
		"ListConnections"), "ao", SETTINGS_LIST);
}

static bool next_profile_call(void)
{
	if (path_index >= path_count)
		return false;
	return request(dbus_message_new_method_call(owner, paths[path_index++], CONNECTION,
		"GetSettings"), "a{sa{sv}}", PROFILE_SETTINGS);
}

/* NetworkManager NM_802_11_AP_SEC_KEY_MGMT_* flags. */
enum ap_key_management {
	AP_PSK = 0x100, AP_EAP = 0x200, AP_SAE = 0x400, AP_OWE = 0x800,
	AP_OWE_TRANSITION = 0x1000, AP_EAP_SUITE_B = 0x2000
};

static void read_security(DBusMessageIter props, struct dock_wifi_ap *ap)
{
	uint32_t wpa = number(props, "WpaFlags", DBUS_TYPE_UINT32);
	uint32_t rsn = number(props, "RsnFlags", DBUS_TYPE_UINT32);
	uint32_t flags = number(props, "Flags", DBUS_TYPE_UINT32);
	ap->key_management = wpa | rsn;
	if (ap->key_management & AP_PSK)
		ap->security = DOCK_WIFI_PSK;
	else if (rsn & AP_SAE)
		ap->security = DOCK_WIFI_SAE;
	else if (rsn & (AP_OWE | AP_OWE_TRANSITION))
		ap->security = DOCK_WIFI_OWE;
	else
		ap->security = wpa || rsn || (flags & 1) ? DOCK_WIFI_OTHER : DOCK_WIFI_OPEN;
}

static bool profile_matches(const struct dock_wifi_ap *ap, const char *key)
{
	if (!key)
		return ap->security == DOCK_WIFI_OPEN;
	if (!strcmp(key, "wpa-psk"))
		return ap->key_management & AP_PSK;
	if (!strcmp(key, "sae"))
		return ap->key_management & AP_SAE;
	if (!strcmp(key, "owe"))
		return ap->key_management & (AP_OWE | AP_OWE_TRANSITION);
	if (!strcmp(key, "wpa-eap"))
		return ap->key_management & AP_EAP;
	if (!strcmp(key, "wpa-eap-suite-b-192"))
		return ap->key_management & AP_EAP_SUITE_B;
	if (!strcmp(key, "none") || !strcmp(key, "ieee8021x"))
		return ap->security == DOCK_WIFI_OTHER && !ap->key_management;
	return false;
}

static void record_ap(DBusMessageIter props)
{
	struct dock_wifi_ap ap = {0};
	ap.ssid_len = ssid_bytes(props, "Ssid", ap.ssid);
	if (!ap.ssid_len)
		return;
	strcpy(ap.path, paths[path_index - 1]);
	ap.connected = !strcmp(ap.path, active_ap);
	ap.strength = (uint8_t)number(props, "Strength", DBUS_TYPE_BYTE);
	ap.frequency = number(props, "Frequency", DBUS_TYPE_UINT32);
	read_security(props, &ap);
	for (size_t i = 0; i < next.count; ++i) {
		struct dock_wifi_ap *existing = &next.aps[i];
		if (existing->ssid_len != ap.ssid_len || existing->security != ap.security ||
		    existing->key_management != ap.key_management || memcmp(existing->ssid, ap.ssid, ap.ssid_len))
			continue;
		if (ap.connected || (!existing->connected && ap.strength > existing->strength))
			*existing = ap;
		return;
	}
	next.aps[next.count++] = ap;
}

static void record_profile(DBusMessageIter sections)
{
	DBusMessageIter row;
	uint8_t ssid[32];
	size_t len = 0;
	const char *key_mgmt = NULL, *interface = NULL;
	for (; dock_bus_child(&sections, DBUS_TYPE_DICT_ENTRY, &row); dbus_message_iter_next(&sections)) {
		const char *name = dock_bus_string(&row);
		DBusMessageIter props;
		if (!name || !dbus_message_iter_next(&row) || !dock_bus_child(&row, DBUS_TYPE_ARRAY, &props))
			continue;
		if (!strcmp(name, WIFI_SETTING))
			len = ssid_bytes(props, "ssid", ssid);
		else if (!strcmp(name, SECURITY_SETTING))
			key_mgmt = text(props, "key-mgmt");
		else if (!strcmp(name, "connection"))
			interface = text(props, "interface-name");
	}
	if (!len || (interface && *interface && strcmp(interface, next.interface)))
		return;
	for (size_t i = 0; i < next.count; ++i) {
		struct dock_wifi_ap *ap = &next.aps[i];
		if (ap->ssid_len == len && profile_matches(ap, key_mgmt) && !memcmp(ap->ssid, ssid, len) &&
		    (!ap->profile[0] || strcmp(paths[path_index - 1], ap->profile) < 0))
			strcpy(ap->profile, paths[path_index - 1]);
	}
}

static void wifi_reply(enum tam_dbus_status status, DBusMessage *message, void *data)
{
	query = 0;
	if (status == TAM_DBUS_DISCONNECTED || status == TAM_DBUS_TIMEOUT)
		return;
	enum query_step step = (enum query_step)(intptr_t)data;
	DBusMessageIter args, props, value;
	bool ok = status == TAM_DBUS_OK && dbus_message_iter_init(message, &args) &&
		dock_bus_child(&args, DBUS_TYPE_ARRAY, &props);
	bool pending = false;
	switch (step) {
	case ROOT_PROPS:
		if (!ok)
			return;
		next.available = true;
		next.radio = dock_bus_property(props, "WirelessEnabled", false);
		if (dock_bus_dict(props, "Devices", &value))
			paths_from(&value);
		else
			path_count = path_index = 0;
		pending = next_device_call();
		break;
	case DEVICE_PROPS:
		if (ok && number(props, "DeviceType", DBUS_TYPE_UINT32) == 2) {
			unsigned rank = number(props, "State", DBUS_TYPE_UINT32) == 100 ? 2 : 1;
			const char *path = paths[path_index - 1];
			if (rank > device_rank || (rank == device_rank && strcmp(path, next_device) < 0)) {
				device_rank = rank;
				strcpy(next_device, path);
				const char *iface = text(props, "Interface");
				snprintf(next.interface, sizeof next.interface, "%s", iface);
			}
		}
		pending = next_device_call();
		break;
	case WIFI_PROPS:
		active_ap[0] = 0;
		if (ok && dock_bus_dict(props, "AccessPoints", &value)) {
			copy_path(active_ap, text(props, "ActiveAccessPoint"));
			if (dock_bus_dict(props, "LastScan", &args) &&
			    dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT64)
				dbus_message_iter_get_basic(&args, &last_scan);
			paths_from(&value);
			pending = next_ap_call();
		}
		break;
	case AP_PROPS:
		if (ok)
			record_ap(props);
		pending = next_ap_call();
		break;
	case SETTINGS_LIST:
		if (ok) {
			paths_from(&args);
			pending = next_profile_call();
		}
		break;
	case PROFILE_SETTINGS:
		if (ok)
			record_profile(props);
		pending = next_profile_call();
		break;
	}
	if (!pending)
		publish_snapshot();
}

bool network_bus_scanning(void)
{
	return scan_call || scan_timer;
}

static bool scan_end(void *data)
{
	(void)data;
	atom_loop_timer_cancel(atom_main_loop(), scan_timer);
	scan_requested = false;
	scan_timer = 0;
	if (publish)
		publish(&current);
	network_bus_refresh(false);
	return false;
}

static void scan_reply(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)reply;
	(void)data;
	scan_call = 0;
	if (status != TAM_DBUS_OK || !scan_timer)
		scan_end(NULL);
}

static void start_scan(void)
{
	if (!current.radio || !device[0] || scan_call || scan_timer)
		return;
	DBusMessage *message = dbus_message_new_method_call(owner, device, WIRELESS, "RequestScan");
	if (!message)
		return;
	DBusMessageIter args, empty = DBUS_MESSAGE_ITER_INIT_CLOSED;
	dbus_message_iter_init_append(message, &args);
	if (!dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &empty) ||
	    !dbus_message_iter_close_container(&args, &empty)) {
		dbus_message_iter_abandon_container_if_open(&args, &empty);
		dbus_message_unref(message);
		return;
	}
	scan_baseline = last_scan;
	scan_call = dock_bus_send(nm.bus, message, owner, "", QUERY_MS, scan_reply, NULL);
	if (scan_call) {
		scan_timer = atom_loop_timer(atom_main_loop(), 8000, scan_end, NULL);
		if (publish)
			publish(&current);
	}
}

void network_bus_refresh(bool scan)
{
	if (!owner)
		return;
	scan_requested |= scan;
	if (scan)
		start_scan();
	if (query) {
		query_dirty = true;
		return;
	}
	query_dirty = false;
	memset(&next, 0, sizeof next);
	next_device[0] = 0;
	device_rank = 0;
	request(dock_bus_get(owner, ROOT, NM, NULL), "a{sv}", ROOT_PROPS);
}

static void nm_signal(DBusMessage *message, void *data)
{
	(void)data;
	const char *iface = dbus_message_get_interface(message);
	if (!iface)
		return;
	if (dbus_message_is_signal(message, DOCK_PROPERTIES, "PropertiesChanged") &&
	    dbus_message_has_signature(message, "sa{sv}as") &&
	    device[0] && dbus_message_has_path(message, device)) {
		DBusMessageIter args, dict, value;
		if (dbus_message_iter_init(message, &args) &&
		    !strcmp(dock_bus_string(&args), WIRELESS) && dbus_message_iter_next(&args) &&
		    dock_bus_child(&args, DBUS_TYPE_ARRAY, &dict) && dock_bus_dict(dict, "LastScan", &value) &&
		    dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_INT64) {
			dbus_message_iter_get_basic(&value, &last_scan);
			if (scan_timer && last_scan != scan_baseline)
				scan_end(NULL);
		}
	}
	if (!strncmp(iface, NM, sizeof NM - 1) || !strcmp(iface, DOCK_PROPERTIES))
		network_bus_refresh(false);
}

static void reset(void)
{
	tam_dbus_cancel(nm.bus, query);
	tam_dbus_cancel(nm.bus, signals);
	tam_dbus_cancel(nm.bus, scan_call);
	tam_dbus_cancel(nm.bus, radio_call);
	tam_dbus_cancel(nm.bus, action.call);
	atom_loop_timer_cancel(atom_main_loop(), scan_timer);
	atom_loop_timer_cancel(atom_main_loop(), action.timer);
	query = signals = scan_call = radio_call = action.call = 0;
	scan_requested = query_dirty = false;
	scan_timer = action.timer = 0;
	last_scan = -1;
	memset(&current, 0, sizeof current);
	device[0] = 0;
	free(owner);
	owner = NULL;
}

static void nm_owner(const char *name, void *data)
{
	(void)data;
	reset();
	if (action.done)
		action_finish(false);
	owner = *name ? strdup(name) : NULL;
	if (publish)
		publish(&current);
	if (owner) {
		signals = tam_dbus_subscribe(nm.bus, owner, NULL, NULL, NULL, NULL, nm_signal, NULL);
		network_bus_refresh(false);
	}
}

void network_bus_start(void (*changed)(const struct dock_wifi_state *))
{
	publish = changed;
	dock_bus_start(&nm, DBUS_BUS_SYSTEM, NM, nm_owner, NULL);
}

void network_bus_stop(void)
{
	reset();
	action.done = NULL;
	action.saved[0] = action.active[0] = 0;
	publish = NULL;
	dock_bus_stop(&nm);
}

static void radio_done(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)status;
	(void)reply;
	(void)data;
	radio_call = 0;
	network_bus_refresh(false);
}

bool network_bus_toggle(bool radio)
{
	if (!owner || radio_call)
		return false;
	dbus_bool_t enabled = radio;
	DBusMessage *call = dock_bus_set(owner, ROOT, NM, "WirelessEnabled", "b", &enabled);
	if (call)
		dbus_message_set_allow_interactive_authorization(call, TRUE);
	radio_call = dock_bus_send(nm.bus, call, owner, "", 5000, radio_done, NULL);
	return radio_call != 0;
}

static bool property(DBusMessageIter *dict, const char *key, const char *sig, const void *data, int len)
{
	DBusMessageIter entry = DBUS_MESSAGE_ITER_INIT_CLOSED, boxed = DBUS_MESSAGE_ITER_INIT_CLOSED;
	DBusMessageIter array = DBUS_MESSAGE_ITER_INIT_CLOSED;
	bool ok = dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
		dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key) &&
		dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, sig, &boxed);
	if (ok && !strcmp(sig, "ay")) {
		ok = dbus_message_iter_open_container(&boxed, DBUS_TYPE_ARRAY, "y", &array) &&
			dbus_message_iter_append_fixed_array(&array, DBUS_TYPE_BYTE, &data, len) &&
			dbus_message_iter_close_container(&boxed, &array);
	} else if (ok) {
		ok = dbus_message_iter_append_basic(&boxed, DBUS_TYPE_STRING, data);
	}
	if (ok && dbus_message_iter_close_container(&entry, &boxed) &&
	    dbus_message_iter_close_container(dict, &entry))
		return true;
	dbus_message_iter_abandon_container_if_open(&boxed, &array);
	dbus_message_iter_abandon_container_if_open(&entry, &boxed);
	dbus_message_iter_abandon_container_if_open(dict, &entry);
	return false;
}

static bool section(DBusMessageIter *profile, const char *name, DBusMessageIter *entry,
	DBusMessageIter *dict)
{
	return dbus_message_iter_open_container(profile, DBUS_TYPE_DICT_ENTRY, NULL, entry) &&
		dbus_message_iter_append_basic(entry, DBUS_TYPE_STRING, &name) &&
		dbus_message_iter_open_container(entry, DBUS_TYPE_ARRAY, "{sv}", dict);
}

static bool append_new_profile(DBusMessage *message, const struct dock_wifi_ap *ap,
	const char *password)
{
	DBusMessageIter args, settings = DBUS_MESSAGE_ITER_INIT_CLOSED, entry = DBUS_MESSAGE_ITER_INIT_CLOSED;
	DBusMessageIter dict = DBUS_MESSAGE_ITER_INIT_CLOSED, options = DBUS_MESSAGE_ITER_INIT_CLOSED;
	dbus_message_iter_init_append(message, &args);
	bool ok = dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sa{sv}}", &settings) &&
		section(&settings, WIFI_SETTING, &entry, &dict) &&
		property(&dict, "ssid", "ay", ap->ssid, (int)ap->ssid_len) &&
		dbus_message_iter_close_container(&entry, &dict) &&
		dbus_message_iter_close_container(&settings, &entry);
	const char *key = ap->security == DOCK_WIFI_PSK ? "wpa-psk" :
		ap->security == DOCK_WIFI_SAE ? "sae" : ap->security == DOCK_WIFI_OWE ? "owe" : NULL;
	if (ok && key)
		ok = section(&settings, SECURITY_SETTING, &entry, &dict) &&
			property(&dict, "key-mgmt", "s", &key, 0) &&
			(ap->security == DOCK_WIFI_OWE || (password && *password && dbus_validate_utf8(password, NULL) &&
			 property(&dict, "psk", "s", &password, 0))) &&
			dbus_message_iter_close_container(&entry, &dict) &&
			dbus_message_iter_close_container(&settings, &entry);
	const char *dev = device, *path = ap->path, *persist = "memory";
	if (ok && dbus_message_iter_close_container(&args, &settings) &&
	    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &dev) &&
	    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &path) &&
	    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options) &&
	    property(&options, "persist", "s", &persist, 0) &&
	    dbus_message_iter_close_container(&args, &options))
		return true;
	dbus_message_iter_abandon_container_if_open(&entry, &dict);
	dbus_message_iter_abandon_container_if_open(&settings, &entry);
	dbus_message_iter_abandon_container_if_open(&args, &settings);
	dbus_message_iter_abandon_container_if_open(&args, &options);
	return false;
}

static void action_finish(bool success)
{
	void (*done)(bool) = action.done;
	action.done = NULL;
	action.saved[0] = action.active[0] = 0;
	if (done)
		done(success);
	network_bus_refresh(false);
}

static void cleanup_done(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	(void)result;
	(void)reply;
	(void)data;
	action.call = 0;
	action_finish(false);
}

static void fail_action(void)
{
	if (action.saved[0] && owner) {
		action.call = dock_bus_send(nm.bus, dbus_message_new_method_call(owner,
			action.saved, CONNECTION, "Delete"), owner, "", 5000, cleanup_done, NULL);
		if (action.call)
			return;
	}
	action_finish(false);
}

static void save_done(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	(void)reply;
	(void)data;
	action.call = 0;
	if (result == TAM_DBUS_OK)
		action_finish(true);
	else if (result != TAM_DBUS_DISCONNECTED)
		fail_action();
}

static bool check_activation(void *data);
static void activation_state(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	(void)data;
	action.call = 0;
	DBusMessageIter args, value;
	uint32_t state = 0;
	if (result == TAM_DBUS_DISCONNECTED)
		return;
	if (result == TAM_DBUS_OK && dbus_message_iter_init(reply, &args) &&
	    dock_bus_child(&args, DBUS_TYPE_VARIANT, &value) &&
	    dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32)
		dbus_message_iter_get_basic(&value, &state);
	if (state == 2) { /* NM_ACTIVE_CONNECTION_STATE_ACTIVATED */
		if (!action.saved[0]) {
			action_finish(true);
			return;
		}
		action.call = dock_bus_send(nm.bus, dbus_message_new_method_call(owner,
			action.saved, CONNECTION, "Save"), owner, "", 5000, save_done, NULL);
		if (action.call)
			return;
	} else if (state == 1 && atom_now_ms() < action.deadline) {
		action.timer = atom_loop_timer(atom_main_loop(), 250, check_activation, NULL);
		if (action.timer)
			return;
	}
	fail_action();
}

static bool check_activation(void *data)
{
	(void)data;
	action.timer = 0;
	action.call = dock_bus_send(nm.bus, dock_bus_get(owner, action.active, ACTIVE, "State"),
		owner, "v", QUERY_MS, activation_state, NULL);
	if (!action.call)
		fail_action();
	return false;
}

enum action_step { ACTION_SIMPLE, ACTION_EXISTING, ACTION_NEW };
static void action_reply(enum tam_dbus_status result, DBusMessage *reply, void *data)
{
	enum action_step step = (enum action_step)(intptr_t)data;
	action.call = 0;
	if (result == TAM_DBUS_DISCONNECTED)
		return;
	if (step == ACTION_SIMPLE || result != TAM_DBUS_OK) {
		action_finish(result == TAM_DBUS_OK);
		return;
	}
	DBusMessageIter args;
	if (!dbus_message_iter_init(reply, &args)) {
		fail_action();
		return;
	}
	if (step == ACTION_NEW &&
	    (!copy_path(action.saved, dock_bus_string(&args)) || !dbus_message_iter_next(&args))) {
		fail_action();
		return;
	}
	if (copy_path(action.active, dock_bus_string(&args)))
		check_activation(NULL);
	else
		fail_action();
}

bool network_bus_action(const struct dock_wifi_ap *ap, const char *operation,
	const char *password, void (*done)(bool))
{
	if (!owner || action.done || !device[0] || !ap || !done)
		return false;
	const struct dock_wifi_ap *selected = NULL;
	for (size_t i = 0; i < current.count; ++i) {
		if (!strcmp(current.aps[i].path, ap->path)) {
			selected = &current.aps[i];
			break;
		}
	}
	if (!selected)
		return false;
	ap = selected;
	const char *dev = device, *profile = ap->profile, *path = ap->path;
	DBusMessage *call = NULL;
	enum action_step step = ACTION_SIMPLE;
	bool ok = true;
	const char *signature = "";
	if (!strcmp(operation, "disconnect") && ap->connected) {
		call = dbus_message_new_method_call(owner, dev, DEVICE, "Disconnect");
	} else if (!strcmp(operation, "forget") && !ap->connected && *profile) {
		call = dbus_message_new_method_call(owner, profile, CONNECTION, "Delete");
	} else if (!strcmp(operation, "connect") && *profile) {
		call = dbus_message_new_method_call(owner, ROOT, NM, "ActivateConnection");
		ok = call && dbus_message_append_args(call, DBUS_TYPE_OBJECT_PATH, &profile,
			DBUS_TYPE_OBJECT_PATH, &dev, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
		step = ACTION_EXISTING;
		signature = "o";
	} else if (!strcmp(operation, "connect") && ap->security != DOCK_WIFI_OTHER) {
		call = dbus_message_new_method_call(owner, ROOT, NM, "AddAndActivateConnection2");
		ok = call && append_new_profile(call, ap, password);
		step = ACTION_NEW;
		signature = "ooa{sv}";
	}
	if (!ok && call) {
		dbus_message_unref(call);
		return false;
	}
	if (call)
		dbus_message_set_allow_interactive_authorization(call, TRUE);
	action.call = dock_bus_send(nm.bus, call, owner, signature, 8000,
		action_reply, (void *)(intptr_t)step);
	if (!action.call)
		return false;
	action.deadline = atom_now_ms() + 30000;
	action.done = done;
	return true;
}

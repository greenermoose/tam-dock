/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "bluetooth-widget.h"
#include "dock-bus.h"
#include "network-bus.h"
#include "network-widget.h"
#include "sysinfo-widget.h"
#include "power-profiles.h"
#include "power-widget.h"
#include "tray-widget.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NM "org.freedesktop.NetworkManager"
#define NM_ROOT "/org/freedesktop/NetworkManager"
#define NM_DEV NM_ROOT "/Devices/7"
#define NM_AP NM_ROOT "/AccessPoint/3"
#define NM_PROFILE NM_ROOT "/Settings/4"
#define NM_ACTIVE NM_ROOT "/ActiveConnection/8"
#define PPD "org.freedesktop.UPower.PowerProfiles"
#define LEGACY_PPD "net.hadess.PowerProfiles"
#define WATCHER "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define ITEM "/StatusNotifierItem"
#define BT_ADAPTER "/org/bluez/hci0"
#define BT_DEVICE BT_ADAPTER "/dev_11_22_33_44_55_66"

static DBusConnection *peer;
static bool radio = true, connected, modern, listed = true;
static unsigned registrations, scans, actions;
static bool action_success, pairable, discovering;
static DBusMessage *discovery_response, *menu_response;
static unsigned stops, restored, saves, deletes;
static bool fail_activation;
static struct dock_wifi_state wifi;

bool power_request_save(void) { return true; }
bool tray_request_save(void) { return true; }
static void profiles_changed(void) {}
static void wifi_changed(const struct dock_wifi_state *state) { wifi = *state; }
static void action_done(bool success) { ++actions; action_success = success; }

static DBusMessageIter container(DBusMessageIter *parent, int type, const char *signature)
{
	DBusMessageIter child;
	assert(dbus_message_iter_open_container(parent, type, signature, &child));
	return child;
}

static void end(DBusMessageIter *parent, DBusMessageIter *child)
{
	assert(dbus_message_iter_close_container(parent, child));
}

static void basic(DBusMessageIter *args, int type, const void *value)
{
	assert(dbus_message_iter_append_basic(args, type, value));
}

static void prop(DBusMessageIter *dict, const char *name,
	const char *signature, const void *data)
{
	DBusMessageIter entry = container(dict, DBUS_TYPE_DICT_ENTRY, NULL);
	basic(&entry, DBUS_TYPE_STRING, &name);
	DBusMessageIter value = container(&entry, DBUS_TYPE_VARIANT, signature);
	if (!strcmp(signature, "ay")) {
		DBusMessageIter array = container(&value, DBUS_TYPE_ARRAY, "y");
		assert(dbus_message_iter_append_fixed_array(&array, DBUS_TYPE_BYTE, &data, 4));
		end(&value, &array);
	} else if (!strcmp(signature, "ao") || !strcmp(signature, "as")) {
		DBusMessageIter array = container(&value, DBUS_TYPE_ARRAY, signature + 1);
		if (data)
			basic(&array, signature[1], data);
		end(&value, &array);
	} else {
		basic(&value, signature[0], data);
	}
	end(&entry, &value);
	end(dict, &entry);
}

static void text(DBusMessageIter *dict, const char *name, const char *value)
{
	prop(dict, name, "s", &value);
}

static void path(DBusMessageIter *dict, const char *name, const char *value)
{
	prop(dict, name, "o", &value);
}

static void u32(DBusMessageIter *dict, const char *name, uint32_t value)
{
	prop(dict, name, "u", &value);
}

static void flag(DBusMessageIter *dict, const char *name, dbus_bool_t value)
{
	prop(dict, name, "b", &value);
}

static void ppd(DBusMessageIter *dict)
{
	text(dict, "ActiveProfile", modern ? "performance" : "balanced");
	DBusMessageIter entry = container(dict, DBUS_TYPE_DICT_ENTRY, NULL);
	const char *profiles = "Profiles";
	basic(&entry, DBUS_TYPE_STRING, &profiles);
	DBusMessageIter variant = container(&entry, DBUS_TYPE_VARIANT, "aa{sv}");
	DBusMessageIter list = container(&variant, DBUS_TYPE_ARRAY, "a{sv}");
	DBusMessageIter row = container(&list, DBUS_TYPE_ARRAY, "{sv}");
	text(&row, "Profile", "balanced");
	end(&list, &row);
	row = container(&list, DBUS_TYPE_ARRAY, "{sv}");
	text(&row, "Profile", "power-saver");
	end(&list, &row);
	end(&variant, &list);
	end(&entry, &variant);
	end(dict, &entry);
}

static void add_bluez_interface(DBusMessageIter *interfaces, const char *iface)
{
	DBusMessageIter entry = container(interfaces, DBUS_TYPE_DICT_ENTRY, NULL);
	basic(&entry, DBUS_TYPE_STRING, &iface);
	DBusMessageIter props = container(&entry, DBUS_TYPE_ARRAY, "{sv}");
	if (!strcmp(iface, "org.bluez.Adapter1")) {
		flag(&props, "Powered", true);
		flag(&props, "Pairable", pairable);
		flag(&props, "Discovering", discovering);
		text(&props, "Address", "12:34:56:78:9A:BC");
	} else if (!strcmp(iface, "org.bluez.Device1")) {
		path(&props, "Adapter", BT_ADAPTER);
		text(&props, "Address", "11:22:33:44:55:66");
		text(&props, "Alias", "Headset");
		flag(&props, "Connected", true);
		flag(&props, "Paired", true);
	} else {
		uint8_t percent = 42;
		prop(&props, "Percentage", "y", &percent);
	}
	end(&entry, &props);
	end(interfaces, &entry);
}

static void bluez(DBusMessageIter *args)
{
	DBusMessageIter objects = container(args, DBUS_TYPE_ARRAY, "{oa{sa{sv}}}");
	const char *keys[] = { BT_ADAPTER, BT_DEVICE };
	for (size_t i = 0; i < 2; ++i) {
		DBusMessageIter object = container(&objects, DBUS_TYPE_DICT_ENTRY, NULL);
		basic(&object, DBUS_TYPE_OBJECT_PATH, &keys[i]);
		DBusMessageIter interfaces = container(&object, DBUS_TYPE_ARRAY, "{sa{sv}}");
		add_bluez_interface(&interfaces, i ? "org.bluez.Device1" : "org.bluez.Adapter1");
		if (i)
			add_bluez_interface(&interfaces, "org.bluez.Battery1");
		end(&object, &interfaces);
		end(&objects, &object);
	}
	end(args, &objects);
}

static void get_all(DBusMessageIter *args, const char *iface)
{
	DBusMessageIter dict = container(args, DBUS_TYPE_ARRAY, "{sv}");
	if (!strcmp(iface, PPD) || !strcmp(iface, LEGACY_PPD)) {
		ppd(&dict);
	} else if (!strcmp(iface, "org.kde.StatusNotifierItem")) {
		text(&dict, "Id", "demo");
		text(&dict, "Title", "Private fixture");
		text(&dict, "Status", "Active");
		path(&dict, "Menu", "/Menu");
	} else if (!strcmp(iface, NM)) {
		const char *device = NM_DEV;
		flag(&dict, "WirelessEnabled", radio);
		prop(&dict, "Devices", "ao", &device);
	} else if (!strcmp(iface, NM ".Device")) {
		u32(&dict, "DeviceType", 2);
		u32(&dict, "State", connected ? 100 : 30);
		text(&dict, "Interface", "wlp0");
	} else if (!strcmp(iface, NM ".Device.Wireless")) {
		const char *ap = NM_AP;
		int64_t stamp = scans;
		prop(&dict, "AccessPoints", "ao", &ap);
		prop(&dict, "LastScan", "x", &stamp);
		path(&dict, "ActiveAccessPoint", connected ? ap : "/");
	} else if (!strcmp(iface, NM ".AccessPoint")) {
		uint8_t strength = 71;
		prop(&dict, "Ssid", "ay", "caf\xE9");
		prop(&dict, "Strength", "y", &strength);
		u32(&dict, "RsnFlags", 0x100);
	}
	end(args, &dict);
}

static void saved_profile(DBusMessageIter *args)
{
	DBusMessageIter settings = container(args, DBUS_TYPE_ARRAY, "{sa{sv}}");
	for (unsigned i = 0; i < 2; ++i) {
		const char *name = i ? "802-11-wireless-security" : "802-11-wireless";
		DBusMessageIter entry = container(&settings, DBUS_TYPE_DICT_ENTRY, NULL);
		basic(&entry, DBUS_TYPE_STRING, &name);
		DBusMessageIter props = container(&entry, DBUS_TYPE_ARRAY, "{sv}");
		if (i)
			text(&props, "key-mgmt", "wpa-psk");
		else
			prop(&props, "ssid", "ay", "caf\xE9");
		end(&entry, &props);
		end(&settings, &entry);
	}
	end(args, &settings);
}

static void scan_signal(void)
{
	DBusMessage *signal = dbus_message_new_signal(NM_DEV, DOCK_PROPERTIES, "PropertiesChanged");
	assert(signal);
	DBusMessageIter args;
	dbus_message_iter_init_append(signal, &args);
	const char *iface = NM ".Device.Wireless";
	basic(&args, DBUS_TYPE_STRING, &iface);
	DBusMessageIter dict = container(&args, DBUS_TYPE_ARRAY, "{sv}");
	int64_t stamp = scans;
	prop(&dict, "LastScan", "x", &stamp);
	end(&args, &dict);
	DBusMessageIter empty = container(&args, DBUS_TYPE_ARRAY, "s");
	end(&args, &empty);
	assert(dbus_connection_send(peer, signal, NULL));
	dbus_message_unref(signal);
}

static DBusHandlerResult handle(DBusConnection *connection, DBusMessage *call, void *data)
{
	(void)data;
	if (dbus_message_get_type(call) != DBUS_MESSAGE_TYPE_METHOD_CALL)
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	const char *member = dbus_message_get_member(call);
	DBusMessage *reply = dbus_message_new_method_return(call);
	assert(reply);
	DBusMessageIter args, body;
	dbus_message_iter_init_append(reply, &args);
	if (!strcmp(member, "GetAll")) {
		const char *iface;
		assert(dbus_message_get_args(call, NULL, 's', &iface, 0));
		get_all(&args, iface);
	} else if (!strcmp(member, "GetManagedObjects")) {
		bluez(&args);
	} else if (!strcmp(member, "Get") && dbus_message_has_path(call, WATCHER_PATH)) {
		body = container(&args, DBUS_TYPE_VARIANT, "as");
		DBusMessageIter array = container(&body, DBUS_TYPE_ARRAY, "s");
		const char *item = "org.tamlinux.TrayFixture" ITEM;
		basic(&array, DBUS_TYPE_STRING, &item);
		end(&body, &array);
		end(&args, &body);
	} else if (!strcmp(member, "Get") && dbus_message_has_path(call, NM_ACTIVE)) {
		body = container(&args, DBUS_TYPE_VARIANT, "u");
		uint32_t state = fail_activation ? 4 : 2;
		basic(&body, DBUS_TYPE_UINT32, &state);
		end(&args, &body);
	} else if (!strcmp(member, "RegisterStatusNotifierHost")) {
		++registrations;
	} else if (!strcmp(member, "ListConnections")) {
		body = container(&args, DBUS_TYPE_ARRAY, "o");
		const char *profile = NM_PROFILE;
		if (listed)
			basic(&body, DBUS_TYPE_OBJECT_PATH, &profile);
		end(&args, &body);
	} else if (!strcmp(member, "GetSettings")) {
		saved_profile(&args);
	} else if (!strcmp(member, "RequestScan")) {
		++scans;
		scan_signal();
		} else if (!strcmp(member, "AddAndActivateConnection2")) {
		assert(dbus_message_has_signature(call, "a{sa{sv}}ooa{sv}"));
		DBusMessageIter settings, sections, section, wifi_props, bytes, options;
		assert(dbus_message_iter_init(call, &settings));
		assert(dock_bus_child(&settings, DBUS_TYPE_ARRAY, &sections));
		assert(dock_bus_child(&sections, DBUS_TYPE_DICT_ENTRY, &section));
		assert(!strcmp(dock_bus_string(&section), "802-11-wireless"));
		assert(dbus_message_iter_next(&section));
		assert(dock_bus_child(&section, DBUS_TYPE_ARRAY, &wifi_props));
		assert(dock_bus_dict(wifi_props, "ssid", &bytes));
		assert(dock_bus_child(&bytes, DBUS_TYPE_ARRAY, &wifi_props));
		const uint8_t *raw;
		int len;
		dbus_message_iter_get_fixed_array(&wifi_props, &raw, &len);
		assert(len == 4 && raw[3] == 0xe9);
		assert(dbus_message_iter_next(&sections) &&
		       dock_bus_child(&sections, DBUS_TYPE_DICT_ENTRY, &section) &&
		       dbus_message_iter_next(&section) &&
		       dock_bus_child(&section, DBUS_TYPE_ARRAY, &wifi_props) &&
		       dock_bus_dict(wifi_props, "psk", &bytes));
		assert(!strcmp(dock_bus_string(&bytes), "fixture-password"));
		assert(dbus_message_iter_next(&settings) && !strcmp(dock_bus_string(&settings), NM_DEV));
		assert(dbus_message_iter_next(&settings) && !strcmp(dock_bus_string(&settings), NM_AP));
		assert(dbus_message_iter_next(&settings) && dock_bus_child(&settings, DBUS_TYPE_ARRAY, &options));
		assert(dock_bus_dict(options, "persist", &bytes) && !strcmp(dock_bus_string(&bytes), "memory"));
		const char *profile = NM_PROFILE, *active = NM_ACTIVE;
		connected = !fail_activation;
		listed = true;
		basic(&args, DBUS_TYPE_OBJECT_PATH, &profile);
		basic(&args, DBUS_TYPE_OBJECT_PATH, &active);
		body = container(&args, DBUS_TYPE_ARRAY, "{sv}");
		end(&args, &body);
	} else if (!strcmp(member, "Save")) {
		assert(dbus_message_has_path(call, NM_PROFILE));
		++saves;
	} else if (!strcmp(member, "GetLayout")) {
		assert(dbus_message_has_path(call, "/Menu"));
		uint32_t rev = 1;
		int32_t id = 0;
		basic(&args, DBUS_TYPE_UINT32, &rev);
		DBusMessageIter root = container(&args, DBUS_TYPE_STRUCT, NULL);
		basic(&root, DBUS_TYPE_INT32, &id);
		body = container(&root, DBUS_TYPE_ARRAY, "{sv}");
		end(&root, &body);
		body = container(&root, DBUS_TYPE_ARRAY, "v");
		end(&root, &body);
		end(&args, &root);
		menu_response = reply;
		return DBUS_HANDLER_RESULT_HANDLED;
	} else if (!strcmp(member, "StartDiscovery")) {
		assert(dbus_message_has_path(call, BT_ADAPTER) && pairable);
		discovering = true;
		discovery_response = reply;
		return DBUS_HANDLER_RESULT_HANDLED;
	} else if (!strcmp(member, "StopDiscovery")) {
		assert(dbus_message_has_path(call, BT_ADAPTER));
		++stops;
		discovering = false;
	} else if (!strcmp(member, "ActivateConnection")) {
		const char *profile, *device, *ap, *active = NM_ACTIVE;
		assert(dbus_message_get_args(call, NULL, 'o', &profile, 'o', &device, 'o', &ap, 0));
		assert(!strcmp(profile, NM_PROFILE) && !strcmp(device, NM_DEV) && !strcmp(ap, NM_AP));
		connected = true;
		basic(&args, DBUS_TYPE_OBJECT_PATH, &active);
	} else if (!strcmp(member, "Disconnect")) {
		assert(dbus_message_has_path(call, NM_DEV));
		connected = false;
	} else if (!strcmp(member, "Delete")) {
		assert(dbus_message_has_path(call, NM_PROFILE));
		listed = false;
		++deletes;
	} else if (!strcmp(member, "Set") && dbus_message_has_path(call, BT_ADAPTER)) {
		DBusMessageIter field, value;
		assert(dbus_message_iter_init(call, &field) && dbus_message_iter_next(&field));
		assert(!strcmp(dock_bus_string(&field), "Pairable") && dbus_message_iter_next(&field));
		assert(dock_bus_child(&field, DBUS_TYPE_VARIANT, &value));
		pairable = dock_bus_bool(&value, false);
		restored += !pairable;
	} else if (!strcmp(member, "Set")) {
		assert(dbus_message_has_signature(call, "ssv"));
		radio = false;
	}
	assert(dbus_connection_send(connection, reply, NULL));
	dbus_message_unref(reply);
	return DBUS_HANDLER_RESULT_HANDLED;
}

static bool pump(void *data)
{
	(void)data;
	assert(dbus_connection_read_write_dispatch(peer, 0));
	return true;
}

static void own(const char *name)
{
	assert(dbus_bus_request_name(peer, name, DBUS_NAME_FLAG_DO_NOT_QUEUE, NULL) ==
	       DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
}

#define WAIT_FOR(condition) do { \
	for (unsigned tries = 0; tries < 800 && !(condition); ++tries) \
		assert(tam_loop_iterate(atom_main_loop(), 10) == 0); \
	assert(condition); \
} while (0)

static int bus_name_count(void)
{
	DBusMessage *request = dbus_message_new_method_call(DBUS_SERVICE_DBUS,
		DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "ListNames");
	assert(request);
	DBusMessage *reply = dbus_connection_send_with_reply_and_block(peer, request, 1000, NULL);
	dbus_message_unref(request);
	DBusMessageIter args;
	assert(reply && dbus_message_has_signature(reply, "as") && dbus_message_iter_init(reply, &args));
	int count = dbus_message_iter_get_element_count(&args);
	dbus_message_unref(reply);
	return count;
}

static void verify_offline(void)
{
	const char *const flags[] = {
		"TAMLINUX_NETWORK_OFFLINE", "TAMLINUX_BLUETOOTH_OFFLINE",
		"TAMLINUX_POWER_OFFLINE", "TAMLINUX_SYSINFO_OFFLINE", "TAMLINUX_TRAY_OFFLINE"
	};
	const char *sysinfo = getenv("TAM_NATIVE_TEST_SYSINFO");
	assert(sysinfo && setenv("TAMLINUX_SYSINFO_FIXTURE", sysinfo, 1) == 0);
	for (size_t i = 0; i < sizeof flags / sizeof *flags; ++i)
		assert(setenv(flags[i], "1", 1) == 0);
	int count = bus_name_count();
	network_start(NULL);
	network_update(NULL, true);
	bluetooth_start(NULL);
	bluetooth_update(NULL, true);
	power_start(NULL);
	power_update(NULL, true);
	sysinfo_start(NULL);
	sysinfo_update(NULL, true);
	tray_start(NULL);
	tray_update(NULL, NULL, true);
	assert(bus_name_count() == count);
	network_stop();
	bluetooth_stop();
	power_stop();
	sysinfo_stop();
	tray_stop();
	for (size_t i = 0; i < sizeof flags / sizeof *flags; ++i)
		assert(unsetenv(flags[i]) == 0);
	assert(unsetenv("TAMLINUX_SYSINFO_FIXTURE") == 0);
}

int main(void)
{
	const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
	assert(address && setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1) == 0);
	peer = dbus_bus_get_private(DBUS_BUS_SESSION, NULL);
	assert(peer && dbus_connection_add_filter(peer, handle, NULL, NULL));
	dbus_connection_set_exit_on_disconnect(peer, FALSE);
	int timer = tam_loop_timer(atom_main_loop(), 1, pump, NULL);
	assert(timer > 0);
	own(LEGACY_PPD);
	own(NM);
	own("org.bluez");
	own("org.tamlinux.TrayFixture");

	assert(atom_init() == 0);
	verify_offline();
	tray_start(NULL);
	tray_update(NULL, NULL, true);
	dock_profiles_subscribe(DOCK_PROFILE_POWER, profiles_changed);
	network_bus_start(wifi_changed);
	bluetooth_start(NULL);
	bluetooth_update(NULL, true);
	WAIT_FOR(wifi.available && wifi.count == 1 && wifi.aps[0].profile[0]);
	assert(wifi.aps[0].ssid_len == 4 && wifi.aps[0].ssid[3] == 0xe9 && wifi.aps[0].strength == 71);
	WAIT_FOR(strstr(bluetooth_tooltip(), "Headset · 42%") != NULL);
	WAIT_FOR(!strcmp(dock_profiles_current()->active, "balanced"));
	assert(dock_profiles_current()->count == 2);
	assert(!strcmp(dock_profiles_current()->names[0], "power-saver"));
	assert(!tray_visible());
	own(WATCHER);
	WAIT_FOR(tray_visible());
	assert(registrations == 1 && strstr(tray_tooltip(), "Private fixture"));
	atom_widget *tray_popup = atom_win_offscreen(400, 600, 120);
	assert(tray_popup && tray_menu_panel(tray_popup, NULL, 0));
	WAIT_FOR(menu_response != NULL);
	DBusMessage *signal = dbus_message_new_signal(WATCHER_PATH, WATCHER, "StatusNotifierItemUnregistered");
	assert(signal);
	const char *item = "org.tamlinux.TrayFixture" ITEM;
	assert(dbus_message_append_args(signal, 's', &item, 0));
	assert(dbus_connection_send(peer, signal, NULL));
	dbus_message_unref(signal);
	WAIT_FOR(!tray_visible());
	assert(dbus_connection_send(peer, menu_response, NULL));
	dbus_message_unref(menu_response);
	for (unsigned i = 0; i < 10; ++i)
		assert(tam_loop_iterate(atom_main_loop(), 10) == 0);
	assert(!tray_menu_panel(NULL, NULL, 0));
	atom_del(tray_popup);

	atom_widget *bt_popup = atom_win_offscreen(400, 600, 120);
	assert(bt_popup && bluetooth_panel(bt_popup, NULL));
	WAIT_FOR(discovery_response != NULL);
	atom_del(bt_popup);
	assert(dbus_connection_send(peer, discovery_response, NULL));
	dbus_message_unref(discovery_response);
	WAIT_FOR(stops == 1 && restored == 1);
	assert(!pairable && !discovering);

	modern = true;
	own(PPD);
	WAIT_FOR(!strcmp(dock_profiles_current()->active, "performance"));
	network_bus_refresh(true);
	WAIT_FOR(scans == 1);
	assert(network_bus_action(&wifi.aps[0], "connect", NULL, action_done));
	WAIT_FOR(actions == 1 && wifi.aps[0].connected);
	assert(action_success);
	assert(network_bus_action(&wifi.aps[0], "disconnect", NULL, action_done));
	WAIT_FOR(actions == 2 && !wifi.aps[0].connected);
	assert(action_success);
	assert(network_bus_action(&wifi.aps[0], "forget", NULL, action_done));
	WAIT_FOR(actions == 3 && !wifi.aps[0].profile[0]);
	assert(action_success && deletes == 1);
	fail_activation = true;
	assert(network_bus_action(&wifi.aps[0], "connect", "fixture-password", action_done));
	WAIT_FOR(actions == 4);
	assert(!action_success && deletes == 2 && saves == 0);
	fail_activation = false;
	assert(network_bus_action(&wifi.aps[0], "connect", "fixture-password", action_done));
	WAIT_FOR(actions == 5);
	assert(action_success && saves == 1);
	assert(network_bus_toggle(false));
	WAIT_FOR(!wifi.radio);

	bluetooth_stop();
	network_bus_stop();
	dock_profiles_unsubscribe(DOCK_PROFILE_POWER);
	tray_stop();
	tam_loop_timer_cancel(atom_main_loop(), timer);
	dbus_connection_close(peer);
	dbus_connection_unref(peer);
	puts("native-device-bus: ok");
	return 0;
}

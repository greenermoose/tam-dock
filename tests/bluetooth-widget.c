/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/bluetooth-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_name_and_address_helpers(void)
{
	assert(is_uuid_like("0000110b-0000-1000-8000-00805f9b34fb"));
	assert(is_uuid_like("0000110b00001000800000805f9b34fb"));
	assert(is_uuid_like("0x110b"));
	assert(!is_uuid_like("AirPods Pro"));
	assert(is_address_like("AA:BB:CC:DD:EE:FF"));
	assert(is_address_like("aa-bb-cc-dd-ee-ff"));
	assert(!is_address_like("AirPods Pro"));
	assert(valid_address("AA:BB:CC:DD:EE:FF"));
	assert(!valid_address("aa-bb-cc-dd-ee-ff"));
	assert(!valid_address("AA:BB:CC:DD:EE"));
	assert(has_human_name("AirPods Pro"));
	assert(!has_human_name("AA:BB:CC:DD:EE:FF"));
	assert(!has_human_name("0000110b-0000-1000-8000-00805f9b34fb"));
	assert(!has_human_name(""));
	assert(!has_human_name("   "));
}

static void test_icons_and_sections(void)
{
	assert(!strcmp(bluetooth_icon(false, false, false), ""));
	assert(!strcmp(bluetooth_icon(true, false, false), BLUETOOTH_GLYPH_OFF));
	assert(!strcmp(bluetooth_icon(true, true, false), BLUETOOTH_GLYPH_ON));
	assert(!strcmp(bluetooth_icon(true, true, true), BLUETOOTH_GLYPH_CONNECTED));

	assert(!strcmp(hero_status_text(false, false, 0), "No adapter"));
	assert(!strcmp(hero_status_text(true, false, 0), "Turned Off"));
	assert(!strcmp(hero_status_text(true, true, 0), phrases[0]));

	struct bt_device connected = { .connected = true, .paired = true };
	struct bt_device known = { .connected = false, .paired = true };
	struct bt_device discovered = { .connected = false, .paired = false, .trusted = false };
	assert(!strcmp(section_for_device(&connected), "connected"));
	assert(!strcmp(section_for_device(&known), "known"));
	assert(!strcmp(section_for_device(&discovered), "discovered"));
	assert(!strcmp(scroll_section_title("known", true), "PAIRED"));
	assert(!strcmp(scroll_section_title("discovered", true), "AVAILABLE"));
	assert(!strcmp(scroll_section_title("known", false), ""));
	assert(forget_available("known"));
	assert(forget_available("connected"));
	assert(!forget_available("discovered"));
}

static void test_status_parser(void)
{
	parse_status_payload(
		"ADAPTER\tAA:BB:CC:DD:EE:00\tyes\tno\n"
		"DEVICE\t11:22:33:44:55:66\tAirPods Pro\tyes\tyes\tyes\t80\n"
		"DEVICE\t11:22:33:44:55:67\tKeyboard\tno\tyes\tno\t-\n"
		"DEVICE\t11:22:33:44:55:68\tCafe Speaker\tno\tno\tno\t-\n"
		"DEVICE\t11:22:33:44:55:69\tAA:BB:CC:DD:EE:FF\tno\tno\tno\t-\n");
	assert(adapter_present);
	assert(powered);
	assert(!discovering);
	assert(!strcmp(adapter_address, "AA:BB:CC:DD:EE:00"));
	assert(devices && devices->len == 4);
	struct bt_device *air = find_device("11:22:33:44:55:66");
	assert(air && air->connected && air->battery_available && air->battery_percent == 80);
	assert(!strcmp(section_for_device(air), "connected"));
	assert(has_human_name(air->name));
	struct bt_device *hidden = find_device("11:22:33:44:55:69");
	assert(hidden && !has_human_name(hidden->name));
	assert(connected_count() == 1);
	assert(!strcmp(bluetooth_icon(true, true, true), BLUETOOTH_GLYPH_CONNECTED));

	parse_status_payload("ADAPTER\n");
	assert(!adapter_present);
	assert(!powered);
	assert(devices && devices->len == 0);
}

static void test_pending_and_status_text(void)
{
	parse_status_payload(
		"ADAPTER\tAA:BB:CC:DD:EE:00\tyes\tyes\n"
		"DEVICE\t11:22:33:44:55:66\tHeadset\tno\tyes\tyes\t-\n");
	struct bt_device *d = find_device("11:22:33:44:55:66");
	assert(d);
	set_pending(d->address, "connecting");
	g_autofree char *s1 = device_status_text(d, "known");
	assert(!strcmp(s1, "Connecting…"));
	d->connected = true;
	sync_pending();
	assert(!d->pending[0]);
	g_autofree char *s2 = device_status_text(d, "connected");
	assert(!strcmp(s2, ""));
	d->battery_available = true;
	d->battery_percent = 42;
	g_autofree char *s3 = device_status_text(d, "connected");
	assert(!strcmp(s3, "42%"));
}

static void test_address_in_text(void)
{
	assert(address_in_text("bluez_output.11_22_33_44_55_66.1", "11:22:33:44:55:66"));
	assert(address_in_text("api.bluez5.address = \"11:22:33:44:55:66\"", "11:22:33:44:55:66"));
	assert(!address_in_text("bluez_output.aa_bb_cc_dd_ee_ff.1", "11:22:33:44:55:66"));
}

static void test_closed_env_shape(void)
{
	g_auto(GStrv) env = closed_env_argv();
	assert(env && env[0] && !strcmp(env[0], "/usr/bin/env"));
	assert(env[1] && !strcmp(env[1], "-i"));
	assert(env[2] && g_str_has_prefix(env[2], "PATH="));
}

static void write_fixture(const char *path, const char *body)
{
	assert(g_file_set_contents(path, body, -1, NULL));
}

static void test_no_adapter_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-bt-none-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "bluetooth-fixture.json", NULL);
	write_fixture(fixture,
		"{\"adapter_present\":false,\"powered\":false,\"discovering\":false,\"devices\":[]}");
	g_setenv("TAMLINUX_BLUETOOTH_OFFLINE", "1", true);
	g_setenv("TAMLINUX_BLUETOOTH_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT", "0", true);
	bluetooth_start(NULL);
	bluetooth_update(NULL, true);
	assert(!bluetooth_visible());
	assert(!strcmp(bluetooth_label(), ""));
	assert(strstr(bluetooth_tooltip(), "No Bluetooth adapter"));
	assert(g_strcmp0(g_getenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT"), "0") == 0);
	bluetooth_stop();
	g_unsetenv("TAMLINUX_BLUETOOTH_OFFLINE");
	g_unsetenv("TAMLINUX_BLUETOOTH_FIXTURE");
	g_unsetenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_powered_off_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-bt-off-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "bluetooth-fixture.json", NULL);
	write_fixture(fixture,
		"{\"adapter_present\":true,\"adapter\":\"AA:BB:CC:DD:EE:00\","
		"\"powered\":false,\"discovering\":false,\"devices\":[]}");
	g_setenv("TAMLINUX_BLUETOOTH_OFFLINE", "1", true);
	g_setenv("TAMLINUX_BLUETOOTH_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT", "0", true);
	bluetooth_start(NULL);
	bluetooth_update(NULL, true);
	assert(bluetooth_visible());
	assert(!strcmp(bluetooth_label(), BLUETOOTH_GLYPH_OFF));
	assert(strstr(bluetooth_tooltip(), "Bluetooth off"));
	bluetooth_toggle_power();
	assert(powered);
	assert(!strcmp(bluetooth_label(), BLUETOOTH_GLYPH_ON));
	bluetooth_stop();
	g_unsetenv("TAMLINUX_BLUETOOTH_OFFLINE");
	g_unsetenv("TAMLINUX_BLUETOOTH_FIXTURE");
	g_unsetenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-bt-on-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "bluetooth-fixture.json", NULL);
	write_fixture(fixture,
		"{\"adapter_present\":true,\"adapter\":\"AA:BB:CC:DD:EE:00\","
		"\"powered\":true,\"discovering\":true,\"devices\":["
		"{\"address\":\"11:22:33:44:55:66\",\"name\":\"AirPods Pro\","
		"\"connected\":true,\"paired\":true,\"trusted\":true,\"battery\":72},"
		"{\"address\":\"11:22:33:44:55:67\",\"name\":\"Keyboard\","
		"\"connected\":false,\"paired\":true,\"trusted\":true},"
		"{\"address\":\"11:22:33:44:55:68\",\"name\":\"Cafe Speaker\","
		"\"connected\":false,\"paired\":false,\"trusted\":false}"
		"]}");
	g_setenv("TAMLINUX_BLUETOOTH_OFFLINE", "1", true);
	g_setenv("TAMLINUX_BLUETOOTH_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT", "0", true);
	bluetooth_start(NULL);
	bluetooth_update(NULL, true);
	assert(bluetooth_visible());
	assert(!strcmp(bluetooth_label(), BLUETOOTH_GLYPH_CONNECTED));
	assert(strstr(bluetooth_tooltip(), "AirPods Pro"));
	assert(strstr(bluetooth_tooltip(), "72%"));
	assert(devices && devices->len == 3);
	bluetooth_refresh();
	assert(g_strcmp0(g_getenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT"), "0") == 0);
	bluetooth_stop();
	g_unsetenv("TAMLINUX_BLUETOOTH_OFFLINE");
	g_unsetenv("TAMLINUX_BLUETOOTH_FIXTURE");
	g_unsetenv("TAMLINUX_BLUETOOTH_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

int main(void)
{
	test_name_and_address_helpers();
	test_icons_and_sections();
	test_status_parser();
	test_pending_and_status_text();
	test_address_in_text();
	test_closed_env_shape();
	test_no_adapter_fixture();
	test_powered_off_fixture();
	test_offline_lifecycle();
	puts("bluetooth-widget: ok");
	return 0;
}

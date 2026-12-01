/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/power-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

/* main.c owns the settings file in the dock; the unit test stubs it. */
bool power_request_save(void)
{
	return true;
}

static void test_parse_battery_charging(void)
{
	assert(parse_battery(
		"percentage\t72%\n"
		"state\tcharging\n"
		"rate\t12.3W\n"
		"size\t56Wh\n"
		"time\t1h 20m\n"
		"cycles\t214\n"
		"threshold\t80%\n"));
	assert(present);
	assert(state == POWER_CHARGING);
	assert(percentage == 72);
	assert(!strcmp(rate, "12.3W"));
	assert(!strcmp(size_wh, "56Wh"));
	assert(!strcmp(time_left, "1h 20m"));
	assert(!strcmp(cycles, "214"));
	assert(!strcmp(threshold, "80%"));
	assert(discharging() == false);
	assert(threshold_active() == false);
	assert(battery_full() == false);
	assert(!strcmp(mode_label(), "Charging"));
	assert(battery_glyph() == charging_icons[7]);
	assert(strstr(build_tooltip(), "Battery 72%"));
}

static void test_parse_battery_discharging(void)
{
	assert(parse_battery(
		"percentage\t5%\n"
		"state\tdischarging\n"
		"rate\t8.1W\n"
		"size\t56Wh\n"
		"time\t32m\n"));
	assert(discharging() == true);
	assert(!strcmp(mode_label(), "On battery"));
	assert(battery_glyph() == default_icons[0]);
}

static void test_parse_battery_holding(void)
{
	assert(parse_battery(
		"percentage\t80%\n"
		"state\tholding\n"
		"rate\t0.1W\n"
		"size\t56Wh\n"
		"time\t\n"
		"threshold\t80%\n"));
	assert(state == POWER_HOLDING);
	assert(threshold_active() == true);
	assert(!strcmp(mode_label(), "Threshold"));
	/* Held batteries show the resting icon, not the charging one. */
	assert(battery_glyph() == default_icons[8]);
	assert(battery_full() == false);
}

static void test_parse_battery_full(void)
{
	assert(parse_battery("percentage\t100%\nstate\tfully-charged\n"));
	assert(state == POWER_FULL);
	assert(battery_full() == true);
	assert(battery_glyph() == charging_icons[9]);
	assert(!strcmp(mode_label(), "Fully charged"));
}

static void test_parse_battery_pending_charge(void)
{
	assert(parse_battery("percentage\t45%\nstate\tpending-charge\n"));
	assert(state == POWER_HOLDING);
	assert(threshold_active() == true);
	assert(!strcmp(mode_label(), "Threshold"));
}

static void test_parse_battery_absent(void)
{
	assert(parse_battery("") == false);
	assert(!present);
	assert(percentage == -1);
	assert(!strcmp(battery_glyph(), GLYPH_UNKNOWN));
	assert(parse_battery(NULL) == false);
	assert(!present);
	assert(parse_battery("garbage without tabs\nmore garbage\n") == false);
	assert(!present);
	assert(power_visible() == false);
}

static void test_parse_profiles(void)
{
	parse_profiles("power-saver\t0\nbalanced\t1\nperformance\t0\n", 0);
	assert(profile_count == 3);
	assert(!strcmp(active_profile, "balanced"));
	/* Refreshes preserve the cursor; opening the panel snaps to active. */
	assert(profile_cursor == 0);
	snap_cursor_to_active();
	assert(profile_cursor == 1);
	assert(!strcmp(profile_glyph("power-saver"), GLYPH_SAVER));
	assert(!strcmp(profile_glyph("balanced"), GLYPH_BALANCED));
	assert(!strcmp(profile_glyph("performance"), GLYPH_PERFORMANCE));
	assert(!strcmp(profile_glyph("turbo"), GLYPH_UNKNOWN));
}

static void test_parse_profiles_empty_keeps_previous(void)
{
	/* Transient empty payloads keep the previous list. */
	parse_profiles("", 0);
	assert(profile_count == 3);
	assert(!strcmp(active_profile, "balanced"));
	parse_profiles("garbage\n", 0);
	assert(profile_count == 3);
	parse_profiles(NULL, 0);
	assert(profile_count == 3);
}

static void test_clamp_index(void)
{
	assert(clamp_index(0, 0) == 0);
	assert(clamp_index(5, 0) == 0);
	assert(clamp_index(-1, 3) == 0);
	assert(clamp_index(9, 3) == 2);
	assert(clamp_index(1, 3) == 1);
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

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-power-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "power-fixture.json", NULL);
	write_fixture(fixture,
		"{\"battery\":{\"percentage\":\"72%\",\"state\":\"charging\","
		"\"rate\":\"12.3W\",\"size\":\"56Wh\",\"time\":\"1h 20m\","
		"\"cycles\":\"214\",\"threshold\":\"80%\"},"
		"\"profiles\":[\"power-saver\",\"balanced\",\"performance\"],"
		"\"active_profile\":\"balanced\"}");
	g_autofree char *none = g_build_filename(tmp, "power-no-battery.json", NULL);
	write_fixture(none, "{\"profiles\":[]}");
	g_setenv("TAMLINUX_POWER_OFFLINE", "1", true);
	g_setenv("TAMLINUX_POWER_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_POWER_SPAWN_COUNT", "0", true);
	power_start(NULL);
	power_update(NULL, true);
	assert(power_visible() == true);
	assert(strstr(power_tooltip(), "Battery 72%"));
	assert(strstr(power_tooltip(), "Charging"));
	power_toggle_percentage();
	assert(strstr(power_label(), "72%"));
	power_toggle_percentage();
	/* Toggling offline never spawns a helper. */
	assert(g_strcmp0(g_getenv("TAMLINUX_POWER_SPAWN_COUNT"), "0") == 0);
	power_refresh();
	assert(power_visible() == true);
	g_setenv("TAMLINUX_POWER_FIXTURE", none, true);
	power_refresh();
	assert(power_visible() == false);
	power_stop();
	g_unsetenv("TAMLINUX_POWER_OFFLINE");
	g_unsetenv("TAMLINUX_POWER_FIXTURE");
	g_unsetenv("TAMLINUX_POWER_SPAWN_COUNT");
	g_unlink(fixture);
	g_unlink(none);
	g_rmdir(tmp);
}

int main(void)
{
	test_parse_battery_charging();
	test_parse_battery_discharging();
	test_parse_battery_holding();
	test_parse_battery_full();
	test_parse_battery_pending_charge();
	test_parse_battery_absent();
	test_parse_profiles();
	test_parse_profiles_empty_keeps_previous();
	test_clamp_index();
	test_closed_env_shape();
	test_offline_lifecycle();
	puts("power-widget: ok");
	return 0;
}

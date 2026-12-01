/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/display-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_parse_monitors(void)
{
	parse_monitors(
		"OK\n"
		"monitor\tname=DP-2\tx=0\ty=0\tw=2560\th=1440\tphys_w=2560\tphys_h=1440\t"
		"refresh=165000\tusable_x=0\tusable_y=0\tusable_w=2560\tusable_h=1440\t"
		"scale=1.50\ttags=1\tprev_tags=0\tfocused=1\tlayout=wide\tdpms=1\t"
		"description=MSI MP161\tenabled=1\n"
		"monitor\tname=HDMI-A-1\tx=2560\ty=0\tw=1920\th=1080\tphys_w=1920\t"
		"phys_h=1080\trefresh=60000\tusable_x=2560\tusable_y=0\tusable_w=1920\t"
		"usable_h=1080\tscale=1.00\ttags=0\tprev_tags=0\tfocused=0\tlayout=wide\t"
		"dpms=1\tdescription=\tenabled=1\n"
		"END\n");
	assert(outputs && outputs->len == 2);
	struct display_output *a = g_ptr_array_index(outputs, 0);
	assert(!strcmp(a->name, "DP-2"));
	assert(!strcmp(a->description, "MSI MP161"));
	assert(a->w == 2560 && a->h == 1440);
	assert(a->refresh == 165000);
	assert(a->scale == 1.5);
	assert(a->focused && a->dpms && a->enabled);
	struct display_output *b = g_ptr_array_index(outputs, 1);
	assert(!strcmp(b->name, "HDMI-A-1"));
	assert(!b->focused && b->dpms && b->enabled);
	g_autofree char *line = describe_output(a);
	assert(!strcmp(line, "DP-2 2560x1440 @165Hz *"));
}

static void test_parse_monitors_off(void)
{
	parse_monitors(
		"monitor\tname=eDP-1\tx=0\ty=0\tw=1920\th=1080\tphys_w=1920\tphys_h=1080\t"
		"refresh=60000\tusable_x=0\tusable_y=0\tusable_w=1920\tusable_h=1080\t"
		"scale=1.00\ttags=1\tprev_tags=0\tfocused=1\tlayout=tall\tdpms=0\t"
		"description=\tenabled=0\n"
		"END\n");
	assert(outputs && outputs->len == 1);
	struct display_output *a = g_ptr_array_index(outputs, 0);
	assert(!a->dpms && !a->enabled);
	assert(strstr(build_tooltip(), "(off)"));
	assert(strstr(build_tooltip(), "(disabled)"));
}

static void test_parse_monitors_garbage(void)
{
	parse_monitors("garbage\nnot a monitor line\n");
	assert(!outputs || outputs->len == 0);
	parse_monitors(NULL);
	assert(!outputs || outputs->len == 0);
	parse_monitors("OK\nEND\n");
	assert(!outputs || outputs->len == 0);
}

static void test_parse_gamma(void)
{
	unsigned temp = 0;
	bool on = false;
	assert(parse_gamma("OK\ngamma\ttemperature=4500\tenabled=1\nEND\n", &temp, &on));
	assert(temp == 4500 && on);
	assert(parse_gamma("gamma\ttemperature=6500\tenabled=0\n", &temp, &on));
	assert(temp == 6500 && !on);
	assert(!parse_gamma("gamma\ttemperature=oops\tenabled=0\n", &temp, &on));
	assert(!parse_gamma("OK\nEND\n", &temp, &on));
	assert(!parse_gamma(NULL, &temp, &on));
}

static void test_parse_nightlight(void)
{
	bool on = false;
	unsigned temp = 0;
	assert(parse_nightlight("{\"enabled\":true,\"temperature\":4500}", &on, &temp));
	assert(on && temp == 4500);
	assert(parse_nightlight("{\"enabled\":false,\"temperature\":6500}\n", &on, &temp));
	assert(!on && temp == 6500);
	assert(!parse_nightlight("not json", &on, &temp));
	assert(!parse_nightlight("{\"enabled\":\"yes\",\"temperature\":4500}", &on, &temp));
	assert(!parse_nightlight(NULL, &on, &temp));
}

static void test_parse_brightness(void)
{
	bool supported = false;
	int percent = -1;
	char device[128] = "";
	parse_brightness(
		"enp2s0-0::lan,leds,0,0%,255\n"
		"intel_backlight,backlight,120,60%,200\n",
		&supported, &percent, device, sizeof(device));
	assert(supported && percent == 60 && !strcmp(device, "intel_backlight"));
	parse_brightness("enp2s0-0::lan,leds,0,0%,255\n",
		&supported, &percent, device, sizeof(device));
	assert(!supported && percent == -1);
	parse_brightness("garbage\n", &supported, &percent, device, sizeof(device));
	assert(!supported);
	parse_brightness(NULL, &supported, &percent, device, sizeof(device));
	assert(!supported && percent == -1);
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

static void test_unsupported_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-display-none-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "display-fixture.json", NULL);
	write_fixture(fixture,
		"{\"monitors\":[],"
		"\"gamma\":{\"temperature\":6500,\"enabled\":false},"
		"\"nightlight\":{\"enabled\":false,\"temperature\":6500},"
		"\"brightness\":{\"supported\":false}}");
	g_setenv("TAMLINUX_DISPLAY_OFFLINE", "1", true);
	g_setenv("TAMLINUX_DISPLAY_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_DISPLAY_SPAWN_COUNT", "0", true);
	display_start(NULL);
	display_update(NULL, true);
	assert(display_visible());
	assert(!strcmp(display_label(), DISPLAY_GLYPH));
	assert(strstr(display_tooltip(), "No outputs"));
	assert(strstr(display_tooltip(), "Brightness unsupported"));
	assert(g_strcmp0(g_getenv("TAMLINUX_DISPLAY_SPAWN_COUNT"), "0") == 0);
	display_stop();
	g_unsetenv("TAMLINUX_DISPLAY_OFFLINE");
	g_unsetenv("TAMLINUX_DISPLAY_FIXTURE");
	g_unsetenv("TAMLINUX_DISPLAY_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-display-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "display-fixture.json", NULL);
	write_fixture(fixture,
		"{\"monitors\":["
		"{\"name\":\"DP-2\",\"description\":\"MSI MP161\",\"w\":2560,\"h\":1440,"
		"\"phys_w\":2560,\"phys_h\":1440,\"refresh\":165000,\"scale\":1.5,"
		"\"focused\":true,\"dpms\":true,\"enabled\":true}],"
		"\"gamma\":{\"temperature\":4500,\"enabled\":true},"
		"\"nightlight\":{\"enabled\":true,\"temperature\":4500},"
		"\"brightness\":{\"supported\":true,\"percent\":60,\"device\":\"intel_backlight\"}}");
	g_setenv("TAMLINUX_DISPLAY_OFFLINE", "1", true);
	g_setenv("TAMLINUX_DISPLAY_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_DISPLAY_SPAWN_COUNT", "0", true);
	display_start(NULL);
	display_update(NULL, true);
	assert(strstr(display_tooltip(), "DP-2 2560x1440 @165Hz"));
	assert(strstr(display_tooltip(), "Brightness 60%"));
	assert(strstr(display_tooltip(), "Night light on"));
	display_toggle_nightlight();
	assert(strstr(display_tooltip(), "Night light off"));
	step_brightness(NULL, GINT_TO_POINTER(1));
	assert(strstr(display_tooltip(), "Brightness 65%"));
	step_brightness(NULL, GINT_TO_POINTER(-1));
	step_brightness(NULL, GINT_TO_POINTER(-1));
	assert(strstr(display_tooltip(), "Brightness 55%"));
	display_refresh();
	assert(g_strcmp0(g_getenv("TAMLINUX_DISPLAY_SPAWN_COUNT"), "0") == 0);
	display_stop();
	g_unsetenv("TAMLINUX_DISPLAY_OFFLINE");
	g_unsetenv("TAMLINUX_DISPLAY_FIXTURE");
	g_unsetenv("TAMLINUX_DISPLAY_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

int main(void)
{
	test_parse_monitors();
	test_parse_monitors_off();
	test_parse_monitors_garbage();
	test_parse_gamma();
	test_parse_nightlight();
	test_parse_brightness();
	test_closed_env_shape();
	test_unsupported_fixture();
	test_offline_lifecycle();
	puts("display-widget: ok");
	return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/monitor-widget.c"

#include <assert.h>
#include <stdio.h>

static void test_parse_state_and_align(void)
{
	const char *json =
		"{\"focusedMonitor\":\"DP-1\",\"displays\":["
		"{\"name\":\"HDMI-A-1\",\"description\":\"HP 22cwa\",\"width\":1920,\"height\":1080,"
		"\"refreshRate\":60.0,\"x\":3584,\"y\":72,\"scale\":1.0,\"transform\":0,"
		"\"enabled\":true,\"focused\":false,\"dpmsStatus\":true,\"vrr\":false,"
		"\"workspace\":\"1\",\"brightness\":95,\"brightnessAvailable\":true},"
		"{\"name\":\"DP-2\",\"description\":\"MSI MP161\",\"width\":1920,\"height\":1080,"
		"\"refreshRate\":60.0,\"x\":0,\"y\":288,\"scale\":1.25,\"transform\":0,"
		"\"enabled\":true,\"focused\":false,\"dpmsStatus\":true,\"vrr\":false,"
		"\"workspace\":\"1\",\"brightness\":95,\"brightnessAvailable\":true},"
		"{\"name\":\"DP-1\",\"description\":\"DELL S2725DSM\",\"width\":2560,\"height\":1440,"
		"\"refreshRate\":59.95,\"x\":1536,\"y\":0,\"scale\":1.25,\"transform\":0,"
		"\"enabled\":true,\"focused\":true,\"dpmsStatus\":true,\"vrr\":false,"
		"\"workspace\":\"1\",\"brightness\":71,\"brightnessAvailable\":true}]}";
	assert(parse_state_json(json, strlen(json)));
	assert(live_count == 3);
	/* Sorted left-to-right by x: DP-2, DP-1, HDMI-A-1 */
	assert(strcmp(live_mons[0].name, "DP-2") == 0);
	assert(strcmp(live_mons[1].name, "DP-1") == 0);
	assert(strcmp(live_mons[2].name, "HDMI-A-1") == 0);
	assert(live_mons[1].focused && live_mons[1].brightness == 71);

	recompute_positions(live_mons, live_count, ALIGN_BOTTOM);
	assert(live_mons[0].x == 0 && live_mons[0].y == 288);
	assert(live_mons[1].x == 1536 && live_mons[1].y == 0);
	assert(live_mons[2].x == 3584 && live_mons[2].y == 72);

	g_autofree char *out = serialize_layout_json(live_mons, live_count);
	assert(strstr(out, "\"DP-2\"") && strstr(out, "\"DP-1\"") && strstr(out, "\"HDMI-A-1\""));
}

static void test_parse_profiles_and_text_size(void)
{
	const char *p = "{\"profiles\":[{\"id\":\"user:Default\",\"name\":\"Default\"}],\"ok\":true}";
	assert(parse_profiles_json(p, strlen(p)));
	assert(profile_count == 1);
	assert(strcmp(profiles[0].id, "user:Default") == 0);
	assert(parse_text_size_output("text size: 12 px\ngtk text-scaling-factor: 1.0\n") == 12);
	assert(parse_text_size_output("garbage") == -1);
}

int main(void)
{
	test_parse_state_and_align();
	test_parse_profiles_and_text_size();
	puts("monitor-widget: ok");
	return 0;
}

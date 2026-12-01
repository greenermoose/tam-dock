/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/keyboard-board.c"

#include <assert.h>
#include <stdio.h>

static void test_device_parsing(void)
{
	const char *sample =
		"I: Bus=0019 Vendor=0000 Product=0001 Version=0000\n"
		"N: Name=\"Power Button\"\n"
		"H: Handlers=kbd event0\n"
		"B: KEY=10000000000000 0\n"
		"\n"
		"I: Bus=0003 Vendor=17ef Product=608c Version=0111\n"
		"N: Name=\"LiteOn Lenovo Calliope USB Keyboard\"\n"
		"H: Handlers=sysrq kbd leds event5\n"
		"B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n";
	struct kb_device dev;
	assert(parse_proc_devices(sample, &dev));
	assert(strcmp(dev.vendor, "17ef") == 0);
	assert(strcmp(dev.product, "608c") == 0);
	assert(strcmp(dev.bus_label, "USB") == 0);
	assert(strcmp(dev.short_name, "Lenovo Calliope") == 0);
	assert(dev.event_idx == 5);
	assert(dev.has_leds);
}

static void test_layout_and_binds(void)
{
	struct kb_board board;
	g_autofree char *dir = find_layouts_dir();
	assert(dir != NULL);
	g_autofree char *path = g_build_filename(dir, "lenovo-calliope.json", NULL);
	assert(load_board_json(path, &board, true, "usb-id"));
	assert(strcmp(board.layout_id, "lenovo-calliope") == 0);
	assert(board.cell_count > 80);
	assert(board.width_units > 18.0);
	assert(board.height_units >= 6.0);

	cur_board = board;
	parse_binds_text(
		"bind\tmods=Meta\tkey=q\tlocked=0\taction=close\tdesc=Close window\n"
		"bind\tmods=Meta\tkey=code:10\tlocked=0\taction=tag view 1\tdesc=Switch to tag 1\n"
		"bind\tmods=none\tkey=XF86AudioRaiseVolume\tlocked=0\taction=vol up\tdesc=Volume up\n");
	assert(bind_count == 3);
	assert(binds[0].evdev == 16); /* KEY_Q */
	assert(binds[0].on_board);
	assert(binds[1].evdev == 2);  /* KEY_1 */
	assert(binds[1].on_board);
	assert(binds[2].evdev == 115); /* KEY_VOLUMEUP (not on Calliope) */
	assert(!binds[2].on_board);
}

int main(void)
{
	test_device_parsing();
	test_layout_and_binds();
	puts("keyboard-board: ok");
	return 0;
}

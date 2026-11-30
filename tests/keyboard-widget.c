/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "../src/keyboard-widget.c"

#include <assert.h>
#include <stdio.h>

#define ROW(name, layouts, active, index) \
	"keyboard\tname=" name "\tlayout=" layouts "\tactive_keymap=" active \
	"\tactive_layout_index=" index "\tmain=0\n"

int main(void)
{
	assert(!parse_keyboards(""));
	assert(!parse_keyboards("not a keyboard\n"));
	assert(!parse_keyboards(ROW("Keyboard", "English (US)", "English (US)", "0")));
	assert(!parse_keyboards(ROW("Keyboard", "One, with comma", "One, with comma", "0")));
	assert(!parse_keyboards(ROW("Keyboard", "English (US),German", "German", "-1")));
	assert(!parse_keyboards(ROW("Power Button", "English (US),German", "German", "1")));
	assert(!parse_keyboards(ROW("hl-virtual-keyboard-test", "English (US),German", "German", "1")));

	g_autofree char *layout = parse_keyboards(
		ROW("Keyboard", "English (US),German", "English (US)", "0")
		ROW("Other Keyboard", "English (US),German", "German", "1")
		ROW("Sleep Button", "English (US),German", "English (US)", "2"));
	assert(layout && !strcmp(layout, "German"));
	g_autofree char *fallback = short_label("Portuguese (Brazil)");
	assert(!strcmp(fallback, "POR"));

	briefs = parse_briefs("- name: bogus\n  brief: zzz\n  description: German\n"
		"- layout: 'us'\n  variant: ''\n  brief: 'en'\n  description: English (US)\n"
		"- layout: 'mm'\n  variant: 'zawgyi'\n  brief: 'my-zwg'\n"
		"  description: Burmese (Zawgyi)\n");
	assert(g_hash_table_size(briefs) == 2);
	g_autofree char *en = short_label("English (US)");
	g_autofree char *my = short_label("Burmese (Zawgyi)");
	assert(!strcmp(en, "EN") && !strcmp(my, "MY"));
	g_hash_table_unref(briefs);
	puts("keyboard layout snapshot and label checks passed");
}

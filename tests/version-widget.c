/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "version-widget.h"

#include <glib.h>

static void check(char *actual, const char *expected)
{
	g_assert_cmpstr(actual, ==, expected);
	g_free(actual);
}

int main(void)
{
	check(version_display(NULL, "0.7.8"), "unknown");
	check(version_display("", NULL), "unknown");
	check(version_display("0.7.8-a", NULL), "0.7.8a");
	check(version_display("0.7.8-ab", "0.7.8"), "0.7.8");
	check(version_display("0.7.8-a", "0.7.9"), "0.7.8a");
	check(version_display("0.7.8-a", "0.7.8\n"), "0.7.8a");
	check(version_display("0.7.8-rc.1", "0.7.8"), "0.7.8-rc.1");
	check(version_notes("0.7.8-a", "0.7.8a",
		"Tamlinux 0.7.8-a version notes\r\n\r\n  - Fixture notes.\r\n"),
		"Tamlinux 0.7.8-a version notes\n\n  - Fixture notes.");
	check(version_notes("0.7.8-a", "0.7.8",
		"Tamlinux 0.7.8 version notes\n"
		"  - One two three four five six seven eight nine ten eleven twelve thirteen fourteen."),
		"Tamlinux 0.7.8 version notes\n"
		"  - One two three four five six seven eight nine ten eleven twelve\n"
		"  thirteen fourteen.");
	check(version_notes("0.7.8", "0.7.8", "Tamlinux 0.7.7 version notes\nStale."),
		"Tamlinux 0.7.8 version notes\n\nNo version notes recorded for this version.");
	check(version_notes("unknown", "unknown", "Tamlinux unknown version notes\nStale."),
		"Tamlinux unknown version notes\n\nNo version notes recorded for this version.");
	return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "version-widget.h"

#include <atom/atom.h>
#include <glib.h>

static void check(char *actual, const char *expected)
{
	g_assert_cmpstr(actual, ==, expected);
	g_free(actual);
}

static void noop_cb(atom_widget *w, void *data)
{
	(void)w;
	(void)data;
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
		"Tamlinux 0.7.8-a version notes\n\n\xe2\x80\xa2 Fixture notes.");
	check(version_notes("0.7.8-a", "0.7.8",
		"Tamlinux 0.7.8 version notes\n\n"
		"- First item wrapped\n"
		"  across two lines.\n"
		"* Second item using asterisk\n"
		"  with continuation.\n\n"
		"- Separate group item.\n"),
		"Tamlinux 0.7.8 version notes\n\n"
		"\xe2\x80\xa2 First item wrapped across two lines.\n"
		"\xe2\x80\xa2 Second item using asterisk with continuation.\n\n"
		"\xe2\x80\xa2 Separate group item.");
	check(version_notes("0.7.8", "0.7.8", "Tamlinux 0.7.7 version notes\nStale."),
		"Tamlinux 0.7.8 version notes\n\nNo version notes recorded for this version.");
	check(version_notes("unknown", "unknown", "Tamlinux unknown version notes\nStale."),
		"Tamlinux unknown version notes\n\nNo version notes recorded for this version.");

	g_assert_cmpint(atom_init(), ==, 0);
	g_setenv("TAMLINUX_VERSION", "0.7.15", TRUE);
	g_setenv("TAMLINUX_VERSION_NOTES", "/nonexistent-version-notes.txt", TRUE);
	version_widget_start();

	g_assert_cmpint(version_notes_preferred_width(1920, 1020), ==, 400);
	g_assert_cmpint(version_notes_preferred_width(360, 400), ==, 328);

	atom_widget *bar = atom_win_offscreen(300, 34, 120);
	g_assert_nonnull(bar);
	atom_widget *row = atom_box_add(bar, ATOM_HORIZONTAL);
	atom_widget *btn = version_widget_add(row, noop_cb, NULL, false);
	g_assert_nonnull(btn);
	g_assert_nonnull(atom_win_render(bar));
	atom_del(bar);

	const char *sample =
		"Tamlinux 0.7.15 version notes\n\n"
		"Changes:\n"
		"- Item one wrapped\n"
		"  onto a second line.\n"
		"* Item two.\n";
	atom_widget *narrow = atom_win_offscreen(360, 400, 120);
	atom_widget *ncol = atom_box_add(narrow, ATOM_VERTICAL);
	atom_expand(ncol, 1, 1);
	g_assert_true(version_notes_panel_for(ncol, "0.7.15", "0.7.15", sample));
	g_assert_nonnull(atom_win_render(narrow));
	atom_del(narrow);

	atom_widget *wide = atom_win_offscreen(720, 400, 120);
	atom_widget *wcol = atom_box_add(wide, ATOM_VERTICAL);
	atom_expand(wcol, 1, 1);
	g_assert_true(version_notes_panel_for(wcol, "0.7.15", "0.7.15", "Stale\n- nope"));
	g_assert_nonnull(atom_win_render(wide));
	atom_del(wide);

	version_widget_stop();
	atom_shutdown();
	return 0;
}

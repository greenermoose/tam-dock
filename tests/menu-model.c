/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "menu-model.h"
#include "menu-runtime.h"

#include <atom/atom.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

static void write_file(const char *path, const char *content)
{
	GError *error = NULL;
	g_assert_true(g_file_set_contents(path, content, -1, &error));
	g_assert_no_error(error);
}

static void test_catalog(void)
{
	GError *error = NULL;
	g_autofree char *dir = g_dir_make_tmp("dock-menu.XXXXXX", &error);
	g_assert_no_error(error);
	g_autofree char *path = g_build_filename(dir, "default", NULL);
	g_autofree char *extension = g_build_filename(dir, "extension", NULL);
	write_file(path, "/* default */ {"
		"\"quicklaunch\": {\"label\":\"Quick Launch\"},"
		"\"quicklaunch.stock\": {\"action\":\"true\"},"
		"\"other\": {\"action\":\"printf //literal\",\"aliases\":[\"pick\",\"open-tools\"]},"
		"\"pick\": {\"action\":\"true\"},}");
	struct menu_model *model = menu_model_new(path, extension);
	g_assert_true(menu_model_refresh(model));
	g_assert_false(menu_model_refresh(model));
	dock_json *rows = menu_model_rows(model);
	g_assert_cmpstr(menu_resolve(rows, "pick"), ==, "pick");
	g_assert_cmpstr(menu_resolve(rows, "OPEN_TOOLS"), ==, "other");
	g_assert_cmpstr(menu_resolve(rows, "missing"), ==, "root");
	g_assert_true(menu_visible(rows, NULL, "quicklaunch"));
	g_assert_true(menu_descendant(rows, "quicklaunch.stock", "root"));
	g_assert_true(menu_matches(menu_member(rows, "other"), "other", "Other", "open tools"));

	write_file(extension, "{\"items\":{\"quicklaunch\":{},"
		"\"personal\":{\"parent\":\"quicklaunch\",\"action\":\"true\"},"
		"\"other\":{\"label\":\"New\"}}}");
	g_assert_true(menu_model_refresh(model));
	rows = menu_model_rows(model);
	g_assert_null(menu_member(rows, "quicklaunch.stock"));
	g_assert_true(menu_descendant(rows, "personal", "quicklaunch"));
	g_assert_cmpstr(menu_string(menu_member(rows, "other"), "action"), ==, "printf //literal");
	write_file(extension, "{\"other\": {\"label\": 1}}");
	g_assert_false(menu_model_refresh(model));
	g_assert_true(rows == menu_model_rows(model));
	write_file(extension, "{\"other\": {\"parent\": \"absent\"}}");
	g_assert_false(menu_model_refresh(model));
	g_assert_true(rows == menu_model_rows(model));
	g_assert_cmpint(g_unlink(extension), ==, 0);
	g_assert_false(menu_model_refresh(model));
	write_file(extension, "{}");
	g_assert_true(menu_model_refresh(model));
	g_assert_nonnull(menu_member(menu_model_rows(model), "quicklaunch.stock"));
	menu_model_free(model);
	g_assert_cmpint(g_unlink(extension), ==, 0);
	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void assert_catalog(const char *path, const char *route)
{
	struct menu_model *model = menu_model_new(path, NULL);
	g_assert_true(menu_model_refresh(model));
	dock_json *rows = menu_model_rows(model);
	g_assert_cmpstr(menu_resolve(rows, "quick"), ==, route);
	g_assert_true(menu_visible(rows, NULL, route));
	menu_model_free(model);
}

static void changed(void) {}

static void wait_for(bool (*condition)(void), unsigned milliseconds)
{
	uint64_t until = atom_now_ms() + milliseconds;
	while (!condition() && atom_now_ms() < until)
		atom_loop_iterate(atom_main_loop(), 20);
	g_assert_true(condition());
}

static bool guards_ready(void)
{
	return menu_runtime_guards() != NULL;
}

static bool providers_ready(void)
{
	return menu_runtime_provider_rows("fonts") && menu_runtime_provider_rows("text-sizes");
}

static bool fonts_refreshed(void)
{
	dock_json *rows = menu_runtime_provider_rows("fonts");
	return rows && !strcmp(menu_string(dock_json_array_get_idx(rows, 0), "label"), "New font");
}

static void test_runtime(void)
{
	atom_loop_init(atom_main_loop());
	g_assert_true(g_setenv("BASH_FUNC_tam-font-list%%",
		"() { printf '%s\\n' \"Fred's font\" 'Other-font'; }", TRUE));
	g_assert_true(g_setenv("BASH_FUNC_tam-font-current%%", "() { printf %s \"Fred's font\"; }", TRUE));
	g_assert_true(g_setenv("BASH_FUNC_tam-display-text-size%%", "() { printf 'text size: 12 px\\n'; }", TRUE));
	menu_runtime_start(changed);
	dock_json *rows = dock_json_parse("{\"yes\":{\"action\":\"true\",\"checked\":\"true\"},"
		"\"no\":{\"action\":\"true\",\"when\":\"false\"}}");
	menu_runtime_catalog(rows);
	menu_runtime_provider("fonts", true);
	menu_runtime_provider("text-sizes", true);
	wait_for(guards_ready, 3000);
	g_assert_false(menu_visible(rows, menu_runtime_guards(), "no"));
	g_assert_true(menu_runtime_checked("yes"));
	wait_for(providers_ready, 4000);
	dock_json *fonts = menu_runtime_provider_rows("fonts");
	g_assert_cmpuint(dock_json_array_length(fonts), ==, 2);
	dock_json *font = dock_json_array_get_idx(fonts, 0);
	g_assert_true(dock_json_get_boolean(menu_member(font, "checked")));
	g_assert_cmpstr(menu_string(font, "action"), ==, "tam-font-set 'Fred'\\''s font'");
	dock_json *sizes = menu_runtime_provider_rows("text-sizes");
	g_assert_cmpuint(dock_json_array_length(sizes), ==, 13);
	g_assert_true(dock_json_get_boolean(menu_member(dock_json_array_get_idx(sizes, 3), "checked")));
	g_assert_true(g_setenv("BASH_FUNC_tam-font-list%%", "() { printf 'New font\\n'; }", TRUE));
	menu_runtime_provider("fonts", true);
	wait_for(fonts_refreshed, 3000);

	dock_json *slow = dock_json_parse("{\"stale\":{\"when\":\"sleep 10; true\"}}");
	menu_runtime_catalog(slow);
	atom_loop_iterate(atom_main_loop(), 40);
	uint64_t start = atom_now_ms();
	menu_runtime_catalog(rows);
	wait_for(guards_ready, 3000);
	g_assert_cmpuint(atom_now_ms() - start, <, 3000);
	g_assert_null(menu_member(menu_runtime_guards(), "stale"));

	menu_runtime_catalog(slow);
	uint64_t until = atom_now_ms() + 5200;
	while (atom_now_ms() < until)
		atom_loop_iterate(atom_main_loop(), 20);
	g_assert_false(guards_ready());
	menu_runtime_stop();
	dock_json_put(slow);
	dock_json_put(rows);
}

int main(int argc, char **argv)
{
	test_catalog();
	assert_catalog("tests/menu.jsonc", "quicklaunch");
	if (argc > 1)
		assert_catalog(argv[1], "quicklaunch");
	test_runtime();
	return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/tray-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

/* main.c owns the settings file in the dock; the unit test stubs it. */
bool tray_request_save(void)
{
	return true;
}

static void test_split_service_path(void)
{
	char *service = NULL, *path = NULL;
	split_service_path("org.kde.foo", &service, &path);
	assert(!strcmp(service, "org.kde.foo"));
	assert(!strcmp(path, "/StatusNotifierItem"));
	g_free(service);
	g_free(path);
	split_service_path("org.kde.foo/Bar/Item", &service, &path);
	assert(!strcmp(service, "org.kde.foo"));
	assert(!strcmp(path, "/Bar/Item"));
	g_free(service);
	g_free(path);
}

static void test_item_named(void)
{
	assert(item_named("org.kde.localsend", "LocalSend", "localsend"));
	assert(item_named("id", "DropBox Share", "dropbox"));
	assert(item_named("com.foo.bar", "Bar", "bar"));
	assert(!item_named("com.foo.bar", "Bar", "dropbox"));
	assert(!item_named(NULL, NULL, "x"));
}

static void test_owned_by_shell(void)
{
	struct tray_item local = {.id = "localsend", .title = "LocalSend"};
	struct tray_item drop = {.id = "dropbox-1", .title = "Dropbox"};
	struct tray_item other = {.id = "nm-applet", .title = "Network"};
	assert(owned_by_shell(&local, false));
	assert(!owned_by_shell(&drop, false));
	assert(owned_by_shell(&drop, true));
	assert(!owned_by_shell(&other, true));
}

static void test_layout_has_widget(void)
{
	json_object *doc = json_tokener_parse(
		"{\"layout\":{\"left\":[\"fred.workspaces\"],"
		"\"center\":[],\"right\":[{\"id\":\"tamlinux.dropbox\"}]}}");
	assert(layout_has_widget(doc, "tamlinux.dropbox"));
	assert(!layout_has_widget(doc, "tamlinux.tray"));
	assert(!layout_has_widget(NULL, "tamlinux.tray"));
	json_object_put(doc);
}

static GVariant *pixmap_variant(void)
{
	/* 2x1 big-endian ARGB: opaque red, half green. */
	guint8 raw[8] = {0xff, 0xff, 0x00, 0x00, 0x80, 0x00, 0xff, 0x00};
	GVariantBuilder array;
	g_variant_builder_init(&array, G_VARIANT_TYPE("a(iiay)"));
	GVariantBuilder bytes;
	g_variant_builder_init(&bytes, G_VARIANT_TYPE("ay"));
	for (size_t i = 0; i < sizeof(raw); i++)
		g_variant_builder_add(&bytes, "y", raw[i]);
	g_variant_builder_add(&array, "(ii@ay)", 2, 1,
		g_variant_builder_end(&bytes));
	return g_variant_builder_end(&array);
}

static void test_decode_pixmap(void)
{
	struct tray_icon out = {0};
	g_autoptr(GVariant) list = pixmap_variant();
	assert(decode_pixmap(list, &out));
	assert(out.px);
	/* 2x1 red/green averaged across the 22px rows. */
	uint32_t first = out.px[0];
	assert(((first >> 24) & 0xff) > 0xbf);
	assert(((first >> 16) & 0xff) > 0x7f);
	uint32_t last = out.px[ICON_PX - 1];
	assert(((last >> 8) & 0xff) > 0x3f);
	free_icon(&out);
	assert(!out.px);
	GVariant *bad = g_variant_new_string("nope");
	assert(!decode_pixmap(bad, &out));
}

static void test_parse_menu(void)
{
	GVariantBuilder kids;
	g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
	GVariantBuilder props;
	g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&props, "{sv}", "label",
		g_variant_new_string("Open"));
	g_variant_builder_add(&props, "{sv}", "enabled",
		g_variant_new_boolean(true));
	g_variant_builder_add(&props, "{sv}", "visible",
		g_variant_new_boolean(true));
	g_variant_builder_add(&kids, "v",
		g_variant_new("(i@a{sv}@av)", 1,
			g_variant_builder_end(&props),
			g_variant_new("av", NULL)));
	g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&props, "{sv}", "type",
		g_variant_new_string("separator"));
	g_variant_builder_add(&kids, "v",
		g_variant_new("(i@a{sv}@av)", 2,
			g_variant_builder_end(&props),
			g_variant_new("av", NULL)));
	g_autoptr(GVariant) node = g_variant_new("(i@a{sv}@av)", 0,
		g_variant_new("a{sv}", NULL),
		g_variant_builder_end(&kids));
	struct tray_menu *root = parse_layout(node);
	assert(root && root->children->len == 2);
	struct tray_menu *leaf = g_ptr_array_index(root->children, 0);
	assert(!strcmp(leaf->label, "Open") && leaf->enabled && leaf->visible);
	assert(!leaf->separator && leaf->children->len == 0);
	struct tray_menu *sep = g_ptr_array_index(root->children, 1);
	assert(sep->separator);
	free_menu(root);
}

static void test_settings_buckets(void)
{
	g_setenv("TAMLINUX_TRAY_OFFLINE", "1", true);
	tray_start(NULL);
	json_object *settings = json_tokener_parse(
		"{\"pinned\":[\"net\"],\"hidden\":[\"quiet\"]}");
	tray_update(settings, NULL, true);
	g_autoptr(GArray) want_pinned = bucket(true, false);
	g_autoptr(GArray) drawer = bucket(false, false);
	/* Fixture comes from TAMLINUX_TRAY_FIXTURE; without it, empty. */
	assert(want_pinned->len == 0 && drawer->len == 0);
	assert(!tray_visible());
	json_object_put(settings);
	tray_stop();
	g_unsetenv("TAMLINUX_TRAY_OFFLINE");
}

static void write_fixture_env(const char *dir)
{
	g_autofree char *path = g_build_filename(dir, "tray-fixture.json", NULL);
	const char *body =
		"{\"items\":["
		"{\"id\":\"net\",\"title\":\"Network\",\"status\":\"Active\"},"
		"{\"id\":\"chat\",\"title\":\"Chat\",\"status\":\"NeedsAttention\","
		"\"menu\":true},"
		"{\"id\":\"quiet\",\"title\":\"Quiet\",\"status\":\"Passive\"}],"
		"\"pinned\":[\"net\"],\"hidden\":[]}";
	assert(g_file_set_contents(path, body, -1, NULL));
	g_setenv("TAMLINUX_TRAY_FIXTURE", path, true);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-tray-XXXXXX", NULL);
	assert(tmp);
	write_fixture_env(tmp);
	g_setenv("TAMLINUX_TRAY_OFFLINE", "1", true);
	tray_start(NULL);
	json_object *settings = json_tokener_parse(
		"{\"pinned\":[\"net\"],\"hidden\":[]}");
	tray_update(settings, NULL, true);
	assert(tray_visible());
	assert(!strcmp(tray_label(), TRAY_GLYPH));
	/* Passive items stay out of the tooltip and buckets. */
	assert(strstr(tray_tooltip(), "Network"));
	assert(strstr(tray_tooltip(), "Chat !"));
	assert(!strstr(tray_tooltip(), "Quiet"));
	g_autoptr(GArray) want_pinned = bucket(true, false);
	assert(want_pinned->len == 1);
	assert(!tray_toggle_pin("nope"));
	assert(!tray_toggle_hide("nope"));
	/* Pin the drawer item, hide the pinned one. */
	assert(tray_toggle_pin("chat"));
	g_autoptr(GArray) repin = bucket(true, false);
	assert(repin->len == 2);
	assert(tray_toggle_hide("net"));
	g_autoptr(GArray) unpin = bucket(true, false);
	assert(unpin->len == 1);
	/* The drawer hides hidden items; the all bucket keeps them. */
	g_autoptr(GArray) nodrawer = bucket(false, false);
	assert(nodrawer->len == 0);
	g_autoptr(GArray) all = bucket(false, true);
	assert(all->len == 2);
	json_object *values = tray_settings_values();
	assert(json_object_array_length(dock_json_member(values, "pinned")) == 1);
	assert(json_object_array_length(dock_json_member(values, "hidden")) == 1);
	json_object_put(values);
	/* Settings save round-trips the entry. */
	g_autofree char *save = g_build_filename(tmp, "settings.json", NULL);
	values = tray_settings_values();
	assert(tray_save_settings(save, NULL, values));
	json_object_put(values);
	json_object *doc = dock_json_read_file(save, 1 << 20,
		json_type_object, NULL);
	assert(doc);
	json_object *entry = dock_json_member(dock_json_member(doc, "entries"),
		"tamlinux.tray");
	assert(json_object_is_type(entry, json_type_object));
	assert(json_object_array_length(dock_json_member(entry, "pinned")) == 1);
	json_object_put(doc);
	json_object_put(settings);
	tray_stop();
	g_unsetenv("TAMLINUX_TRAY_OFFLINE");
	g_unsetenv("TAMLINUX_TRAY_FIXTURE");
	g_autofree char *fixture = g_build_filename(tmp, "tray-fixture.json",
		NULL);
	g_unlink(fixture);
	g_unlink(save);
	g_rmdir(tmp);
}

static void test_no_items_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-tray-none-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *path = g_build_filename(tmp, "tray-fixture.json", NULL);
	assert(g_file_set_contents(path, "{\"items\":[]}", -1, NULL));
	g_setenv("TAMLINUX_TRAY_FIXTURE", path, true);
	g_setenv("TAMLINUX_TRAY_OFFLINE", "1", true);
	tray_start(NULL);
	tray_update(NULL, NULL, true);
	assert(!tray_visible());
	assert(strstr(tray_tooltip(), "No tray items"));
	tray_stop();
	g_unsetenv("TAMLINUX_TRAY_OFFLINE");
	g_unsetenv("TAMLINUX_TRAY_FIXTURE");
	g_unlink(path);
	g_rmdir(tmp);
}

int main(void)
{
	test_split_service_path();
	test_item_named();
	test_owned_by_shell();
	test_layout_has_widget();
	test_decode_pixmap();
	test_parse_menu();
	test_settings_buckets();
	test_offline_lifecycle();
	test_no_items_fixture();
	puts("tray-widget: ok");
	return 0;
}

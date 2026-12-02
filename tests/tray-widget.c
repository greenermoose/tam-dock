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
	dock_json *doc = dock_json_parse(
		"{\"layout\":{\"left\":[\"fred.workspaces\"],"
		"\"center\":[],\"right\":[{\"id\":\"tamlinux.dropbox\"}]}}");
	assert(layout_has_widget(doc, "tamlinux.dropbox"));
	assert(!layout_has_widget(doc, "tamlinux.tray"));
	assert(!layout_has_widget(NULL, "tamlinux.tray"));
	dock_json_put(doc);
}

static void test_decode_pixmap(void)
{
	const uint8_t raw[] = {0xff, 0xff, 0, 0, 0x80, 0, 0xff, 0};
	const uint8_t *data = raw;
	int32_t width = 2, height = 1;
	DBusMessage *message = dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN);
	assert(message);
	DBusMessageIter args, array, entry, bytes;
	dbus_message_iter_init_append(message, &args);
	assert(dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "(iiay)", &array));
	assert(dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &width));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &height));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "y", &bytes));
	assert(dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &data, sizeof raw));
	assert(dbus_message_iter_close_container(&entry, &bytes));
	assert(dbus_message_iter_close_container(&array, &entry));
	assert(dbus_message_iter_close_container(&args, &array));
	assert(dbus_message_iter_init(message, &args));
	struct tray_icon out = {0};
	assert(decode_pixmap(&args, &out));
	uint32_t first = out.px[0], last = out.px[ICON_PX - 1];
	assert(((first >> 24) & 0xff) > 0xbf);
	assert(((first >> 16) & 0xff) > 0x7f);
	assert(((last >> 8) & 0xff) > 0x3f);
	free_icon(&out);
	assert(!out.px);
	dbus_message_iter_next(&args);
	assert(!decode_pixmap(&args, &out));
	dbus_message_unref(message);
}

static void append_menu(DBusMessageIter *args, int32_t id, const char *key, const char *text)
{
	DBusMessageIter node, props, entry, value, children, variant;
	assert(dbus_message_iter_open_container(args, DBUS_TYPE_STRUCT, NULL, &node));
	assert(dbus_message_iter_append_basic(&node, DBUS_TYPE_INT32, &id));
	assert(dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "{sv}", &props));
	if (key) {
		assert(dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
		assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key));
		assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &value));
		assert(dbus_message_iter_append_basic(&value, DBUS_TYPE_STRING, &text));
		assert(dbus_message_iter_close_container(&entry, &value));
		assert(dbus_message_iter_close_container(&props, &entry));
	}
	assert(dbus_message_iter_close_container(&node, &props));
	assert(dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "v", &children));
	if (id == 0) {
		assert(dbus_message_iter_open_container(&children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &variant));
		append_menu(&variant, 1, "label", "Open");
		assert(dbus_message_iter_close_container(&children, &variant));
		assert(dbus_message_iter_open_container(&children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &variant));
		append_menu(&variant, 2, "type", "separator");
		assert(dbus_message_iter_close_container(&children, &variant));
	}
	assert(dbus_message_iter_close_container(&node, &children));
	assert(dbus_message_iter_close_container(args, &node));
}

static void test_parse_menu(void)
{
	DBusMessage *message = dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN);
	assert(message);
	DBusMessageIter args;
	dbus_message_iter_init_append(message, &args);
	append_menu(&args, 0, NULL, NULL);
	assert(dbus_message_iter_init(message, &args));
	unsigned budget = 3;
	struct tray_menu *root = parse_layout(&args, 0, &budget);
	assert(root && root->children->len == 2 && budget == 0);
	struct tray_menu *leaf = (root->children)->data[0];
	assert(!strcmp(leaf->label, "Open") && leaf->enabled && leaf->visible);
	assert(!leaf->separator && leaf->children->len == 0);
	struct tray_menu *sep = (root->children)->data[1];
	assert(sep->separator);
	free_menu(root);
	dbus_message_unref(message);
}

static void test_settings_buckets(void)
{
	g_setenv("TAMLINUX_TRAY_OFFLINE", "1", true);
	tray_start(NULL);
	dock_json *settings = dock_json_parse(
		"{\"pinned\":[\"net\"],\"hidden\":[\"quiet\"]}");
	tray_update(settings, NULL, true);
	DOCK_OWNED(tam_vec_t) * want_pinned = bucket(true, false);
	DOCK_OWNED(tam_vec_t) * drawer = bucket(false, false);
	/* Fixture comes from TAMLINUX_TRAY_FIXTURE; without it, empty. */
	assert(want_pinned->len == 0 && drawer->len == 0);
	assert(!tray_visible());
	dock_json_put(settings);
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
	dock_json *settings = dock_json_parse(
		"{\"pinned\":[\"net\"],\"hidden\":[]}");
	tray_update(settings, NULL, true);
	assert(tray_visible());
	assert(!strcmp(tray_label(), TRAY_GLYPH));
	/* Passive items stay out of the tooltip and buckets. */
	assert(strstr(tray_tooltip(), "Network"));
	assert(strstr(tray_tooltip(), "Chat !"));
	assert(!strstr(tray_tooltip(), "Quiet"));
	DOCK_OWNED(tam_vec_t) * want_pinned = bucket(true, false);
	assert(want_pinned->len == 1);
	assert(!tray_toggle_pin("nope"));
	assert(!tray_toggle_hide("nope"));
	/* Pin the drawer item, hide the pinned one. */
	assert(tray_toggle_pin("chat"));
	DOCK_OWNED(tam_vec_t) * repin = bucket(true, false);
	assert(repin->len == 2);
	assert(tray_toggle_hide("net"));
	DOCK_OWNED(tam_vec_t) * unpin = bucket(true, false);
	assert(unpin->len == 1);
	/* The drawer hides hidden items; the all bucket keeps them. */
	DOCK_OWNED(tam_vec_t) * nodrawer = bucket(false, false);
	assert(nodrawer->len == 0);
	DOCK_OWNED(tam_vec_t) * all = bucket(false, true);
	assert(all->len == 2);
	dock_json *values = tray_settings_values();
	assert(dock_json_array_length(dock_json_member(values, "pinned")) == 1);
	assert(dock_json_array_length(dock_json_member(values, "hidden")) == 1);
	dock_json_put(values);
	/* Settings save round-trips the entry. */
	g_autofree char *save = g_build_filename(tmp, "settings.json", NULL);
	values = tray_settings_values();
	assert(tray_save_settings(save, NULL, values));
	dock_json_put(values);
	dock_json *doc = dock_json_read_file(save, 1 << 20,
		DOCK_JSON_OBJECT, NULL);
	assert(doc);
	dock_json *entry = dock_json_member(dock_json_member(doc, "entries"),
		"tamlinux.tray");
	assert(dock_json_is_type(entry, DOCK_JSON_OBJECT));
	assert(dock_json_array_length(dock_json_member(entry, "pinned")) == 1);
	dock_json_put(doc);
	dock_json_put(settings);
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

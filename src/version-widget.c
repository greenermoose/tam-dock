/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "version-widget.h"

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <string.h>
#include <sys/stat.h>
#include <tam.h>
#include <unistd.h>

enum { METADATA_LIMIT = 16384, NOTES_LIMIT = 65536, NOTES_COLUMNS = 72 };

static const char *installed;
static char *display, *label, *tooltip, *cultivar_path;
static struct stat cultivar_stamp;
static GPtrArray *hover_buttons;

static const char *env_or(const char *name, const char *fallback)
{
	const char *value = g_getenv(name);
	return value && *value ? value : fallback;
}

static char *read_text(const char *path, size_t limit)
{
	int fd = path ? open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC) : -1;
	if (fd < 0)
		return NULL;
	struct stat st;
	g_autofree char *bytes = NULL;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (off_t)limit)
		goto done;
	bytes = g_malloc(limit + 1);
	size_t len = 0;
	while (len <= limit) {
		ssize_t n = read(fd, bytes + len, limit + 1 - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			goto done;
		if (n == 0)
			break;
		len += (size_t)n;
	}
	if (len <= limit && !memchr(bytes, 0, len) && g_utf8_validate(bytes, len, NULL)) {
		close(fd);
		bytes[len] = 0;
		return g_steal_pointer(&bytes);
	}
done:
	close(fd);
	return NULL;
}

char *version_display(const char *installed_version, const char *milestone)
{
	if (!installed_version || !*installed_version)
		return g_strdup("unknown");
	bool letter = g_regex_match_simple("^[0-9]+\\.[0-9]+\\.[0-9]+-[a-z]+$", installed_version,
		G_REGEX_DOLLAR_ENDONLY, 0);
	g_autofree char *base = letter ?
		g_strndup(installed_version, strrchr(installed_version, '-') - installed_version) : NULL;
	if (milestone && g_regex_match_simple("^[0-9]+\\.[0-9]+\\.[0-9]+$", milestone,
	    G_REGEX_DOLLAR_ENDONLY, 0) && !strcmp(milestone, base ? base : installed_version))
		return g_strdup(milestone);
	return letter ? g_strconcat(base, strrchr(installed_version, '-') + 1, NULL) :
		g_strdup(installed_version);
}

static bool notes_header(const char *line, const char *version)
{
	g_autofree char *header = g_strdup_printf("Tamlinux %s version notes", version);
	return g_str_has_prefix(line, header);
}

static void wrap_line(GString *out, char *line)
{
	g_strchomp(line);
	if (g_utf8_strlen(line, -1) <= NOTES_COLUMNS) {
		g_string_append(out, line);
		return;
	}
	size_t indent_len = strspn(line, " \t");
	g_autofree char *indent = line[indent_len] == '-' && g_ascii_isspace(line[indent_len + 1]) ?
		g_strdup("  ") : g_strndup(line, indent_len);
	g_string_append_len(out, line, indent_len);
	g_auto(GStrv) words = g_strsplit_set(line + indent_len, " \t", -1);
	glong column = (glong)indent_len;
	bool first = true;
	for (size_t i = 0; words[i]; i++) {
		if (!*words[i])
			continue;
		glong width = g_utf8_strlen(words[i], -1);
		if (!first) {
			if (column + 1 + width > NOTES_COLUMNS) {
				g_string_append_c(out, '\n');
				g_string_append(out, indent);
				column = (glong)strlen(indent);
			} else {
				g_string_append_c(out, ' ');
				column++;
			}
		}
		g_string_append(out, words[i]);
		column += width;
		first = false;
	}
}

char *version_notes(const char *installed_version, const char *display_version, const char *text)
{
	if (text && installed_version && *installed_version && strcmp(installed_version, "unknown")) {
		g_autofree char *trimmed = g_strdup(text);
		g_auto(GStrv) lines = g_strsplit(g_strstrip(trimmed), "\n", -1);
		if (lines[0] && (notes_header(lines[0], installed_version) ||
		    notes_header(lines[0], display_version))) {
			GString *wrapped = g_string_new(NULL);
			for (size_t i = 0; lines[i]; i++) {
				if (i)
					g_string_append_c(wrapped, '\n');
				wrap_line(wrapped, lines[i]);
			}
			return g_string_free(wrapped, false);
		}
	}
	return g_strdup_printf("Tamlinux %s version notes\n\n"
		"No version notes recorded for this version.", display_version);
}

char *version_widget_notes(void)
{
	const char *path = env_or("TAMLINUX_VERSION_NOTES",
		"/usr/lib/tamlinux/current/share/tamlinux/version-notes.txt");
	g_autofree char *text = read_text(path, NOTES_LIMIT);
	return version_notes(installed, display, text);
}

static char *os_name(void)
{
	const char *override = env_or("TAMLINUX_OS_NAME", NULL);
	if (override)
		return g_strdup(override);
	g_autofree char *release = read_text("/etc/os-release", METADATA_LIMIT);
	const char *keys[] = { "PRETTY_NAME=", "NAME=" };
	if (release) {
		g_auto(GStrv) lines = g_strsplit(release, "\n", -1);
		for (size_t i = 0; i < G_N_ELEMENTS(keys); i++)
			for (size_t j = 0; lines[j]; j++)
				if (g_str_has_prefix(lines[j], keys[i])) {
					const char *name = lines[j] + strlen(keys[i]);
					if (*name == '"')
						name++;
					if (*name)
						return g_strndup(name, strcspn(name, "\""));
				}
	}
	return g_strdup("Arch Linux");
}

static void update_tooltip(void)
{
	const char *cultivar_env = env_or("TAMLINUX_CULTIVAR", NULL);
	g_autofree char *cultivar_file = cultivar_env ? NULL : read_text(cultivar_path, METADATA_LIMIT);
	const char *cultivar = cultivar_env ? cultivar_env : cultivar_file ? g_strstrip(cultivar_file) : "";
	g_autofree char *title = *cultivar ? g_strdup_printf("Tamlinux cultivar %s %s", cultivar, display) :
		g_strdup(label);
	const char *kernel_env = env_or("TAMLINUX_KERNEL_RELEASE", NULL);
	g_autofree char *kernel = kernel_env ? g_strdup(kernel_env) :
		read_text("/proc/sys/kernel/osrelease", METADATA_LIMIT);
	const char *compositor = env_or("TAMLINUX_COMPOSITOR",
		env_or("XDG_CURRENT_DESKTOP", env_or("DESKTOP_SESSION", "tam-pane")));
	const char *compositor_version = env_or("TAMLINUX_HYPRLAND_VERSION", "");
	g_autofree char *os = os_name();
	GString *text = g_string_new(title);
	g_string_append_printf(text, "\n%s", os);
	if (kernel && *g_strstrip(kernel)) {
		char *suffix = strchr(kernel, '-');
		if (suffix)
			*suffix = 0;
		g_string_append_printf(text, " · Linux %s", kernel);
	}
	g_string_append_printf(text, " · %s%s%s\n\nfred.tamversion v0.1.6", compositor,
		*compositor_version ? " " : "", compositor_version);
	g_free(tooltip);
	tooltip = g_string_free(text, false);
	for (guint i = 0; i < hover_buttons->len; i++)
		atom_tooltip_set(g_ptr_array_index(hover_buttons, i), tooltip);
}

void version_widget_settings(json_object *settings)
{
	json_object *milestone = NULL;
	json_object_object_get_ex(settings, "milestoneVersion", &milestone);
	g_free(display);
	display = version_display(installed, json_object_is_type(milestone, json_type_string) ?
		json_object_get_string(milestone) : NULL);
	g_free(label);
	label = g_strconcat("Tamlinux ", display, NULL);
	g_clear_pointer(&tooltip, g_free);
}

void version_widget_start(void)
{
	installed = env_or("TAMLINUX_VERSION", "unknown");
	g_autofree char *config = tam_xdg_base(TAM_XDG_CONFIG);
	if (config && !env_or("TAMLINUX_CULTIVAR", NULL))
		cultivar_path = tam_path_join(config, "tamlinux/cultivar");
	hover_buttons = g_ptr_array_new();
	version_widget_settings(NULL);
}

void version_widget_stop(void)
{
	g_clear_pointer(&hover_buttons, g_ptr_array_unref);
	g_clear_pointer(&cultivar_path, g_free);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&label, g_free);
	g_clear_pointer(&display, g_free);
	cultivar_stamp = (struct stat){0};
}

void version_widget_refresh(void)
{
	if (!hover_buttons->len || !cultivar_path)
		return;
	struct stat next = {0};
	if (stat(cultivar_path, &next) != 0)
		next = (struct stat){0};
	if (next.st_dev == cultivar_stamp.st_dev && next.st_ino == cultivar_stamp.st_ino &&
	    next.st_size == cultivar_stamp.st_size &&
	    next.st_mtim.tv_sec == cultivar_stamp.st_mtim.tv_sec &&
	    next.st_mtim.tv_nsec == cultivar_stamp.st_mtim.tv_nsec &&
	    next.st_ctim.tv_sec == cultivar_stamp.st_ctim.tv_sec &&
	    next.st_ctim.tv_nsec == cultivar_stamp.st_ctim.tv_nsec)
		return;
	cultivar_stamp = next;
	update_tooltip();
}

static void hover_destroyed(atom_widget *button, void *data)
{
	(void)data;
	if (hover_buttons)
		g_ptr_array_remove_fast(hover_buttons, button);
}

atom_widget *version_widget_add(atom_widget *parent, atom_cb action, void *data, bool hover)
{
	atom_widget *button = atom_button_add(parent, label);
	if (!button || atom_on(button, ATOM_CLICKED, action, data) != 0 ||
	    (hover && atom_on(button, ATOM_DESTROY, hover_destroyed, NULL) != 0)) {
		atom_del(button);
		return NULL;
	}
	if (hover) {
		if (!tooltip)
			update_tooltip();
		g_ptr_array_add(hover_buttons, button);
		atom_tooltip_set(button, tooltip);
	}
	return button;
}

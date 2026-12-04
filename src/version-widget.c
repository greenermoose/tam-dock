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

enum { METADATA_LIMIT = 16384, NOTES_LIMIT = 65536,
	NOTES_COMPACT_W = 400, NOTES_BASE_W = 680, NOTES_MAX_W = 960 };

enum note_kind {
	NOTE_HEADING,
	NOTE_PARAGRAPH,
	NOTE_BULLET,
};

struct note_block {
	enum note_kind kind;
	char *text;
	bool group_break;
};

static void note_block_clear(void *data)
{
	struct note_block *block = data;
	g_free(block->text);
}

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

static GArray *parse_note_blocks(const char *installed_version,
	const char *display_version, const char *text);

static char *format_note_blocks(GArray *blocks)
{
	GString *out = g_string_new(NULL);
	for (guint i = 0; i < blocks->len; i++) {
		struct note_block *b = &g_array_index(blocks, struct note_block, i);
		if (i > 0) {
			struct note_block *prev = &g_array_index(blocks, struct note_block, i - 1);
			if (prev->kind == NOTE_HEADING || b->kind == NOTE_PARAGRAPH ||
			    prev->kind == NOTE_PARAGRAPH || b->group_break)
				g_string_append(out, "\n\n");
			else
				g_string_append_c(out, '\n');
		}
		if (b->kind == NOTE_BULLET)
			g_string_append(out, "\xe2\x80\xa2 ");
		g_string_append(out, b->text);
	}
	return g_string_free(out, false);
}

char *version_notes(const char *installed_version, const char *display_version, const char *text)
{
	g_autoptr(GArray) blocks = parse_note_blocks(installed_version, display_version, text);
	return format_note_blocks(blocks);
}

static const char *notes_path(void)
{
	return env_or("TAMLINUX_VERSION_NOTES",
		"/usr/lib/tamlinux/current/share/tamlinux/version-notes.txt");
}

static bool is_bullet_line(const char *s, const char **rest)
{
	if ((s[0] == '-' || s[0] == '*') && (s[1] == ' ' || s[1] == '\t')) {
		const char *p = s + 2;
		while (*p == ' ' || *p == '\t')
			p++;
		*rest = p;
		return true;
	}
	return false;
}

static void flush_note_block(GArray *blocks, enum note_kind *kind,
	GString **text, bool *group_break)
{
	if (!*text)
		return;
	if ((*text)->len > 0) {
		struct note_block b = {
			.kind = *kind,
			.text = g_string_free(*text, false),
			.group_break = *group_break,
		};
		g_array_append_val(blocks, b);
	} else {
		g_string_free(*text, true);
	}
	*text = NULL;
	*group_break = false;
}

static GArray *parse_note_blocks(const char *installed_version,
	const char *display_version, const char *text)
{
	GArray *blocks = g_array_new(false, true, sizeof(struct note_block));
	g_array_set_clear_func(blocks, note_block_clear);

	if (text && installed_version && *installed_version &&
	    strcmp(installed_version, "unknown")) {
		g_autofree char *trimmed = g_strdup(text);
		g_auto(GStrv) lines = g_strsplit(g_strstrip(trimmed), "\n", -1);
		if (lines[0])
			g_strchomp(lines[0]);
		if (lines[0] && (notes_header(lines[0], installed_version) ||
		    notes_header(lines[0], display_version))) {
			struct note_block heading = {
				.kind = NOTE_HEADING,
				.text = g_strdup(lines[0]),
				.group_break = false,
			};
			g_array_append_val(blocks, heading);

			enum note_kind kind = NOTE_PARAGRAPH;
			GString *cur = NULL;
			bool group_break = false;
			bool saw_blank = false;

			for (size_t i = 1; lines[i]; i++) {
				g_strchomp(lines[i]);
				const char *s = lines[i];
				while (*s == ' ' || *s == '\t')
					s++;
				if (!*s) {
					flush_note_block(blocks, &kind, &cur, &group_break);
					saw_blank = true;
					continue;
				}
				const char *item = NULL;
				if (is_bullet_line(s, &item)) {
					flush_note_block(blocks, &kind, &cur, &group_break);
					kind = NOTE_BULLET;
					cur = g_string_new(item);
					group_break = saw_blank;
					saw_blank = false;
				} else if (cur) {
					if (cur->len > 0)
						g_string_append_c(cur, ' ');
					g_string_append(cur, s);
				} else {
					kind = NOTE_PARAGRAPH;
					cur = g_string_new(s);
					group_break = false;
					saw_blank = false;
				}
			}
			flush_note_block(blocks, &kind, &cur, &group_break);
			return blocks;
		}
	}

	struct note_block heading = {
		.kind = NOTE_HEADING,
		.text = g_strdup_printf("Tamlinux %s version notes",
			display_version ? display_version : "unknown"),
	};
	struct note_block empty = {
		.kind = NOTE_PARAGRAPH,
		.text = g_strdup("No version notes recorded for this version."),
	};
	g_array_append_val(blocks, heading);
	g_array_append_val(blocks, empty);
	return blocks;
}

bool version_notes_panel_for(atom_widget *parent, const char *installed_version,
	const char *display_version, const char *text)
{
	atom_widget *scroll = atom_scroller_add(parent);
	if (!scroll)
		return false;
	atom_expand(scroll, 1, 1);
	atom_scroller_keyboard_set(scroll, true);

	atom_widget *content = atom_box_add(scroll, ATOM_VERTICAL);
	if (!content)
		return false;
	atom_box_padding_set(content, 4);
	atom_box_spacing_set(content, 8);
	atom_align(content, ATOM_FILL, ATOM_START);

	g_autoptr(GArray) blocks = parse_note_blocks(installed_version, display_version, text);
	for (guint i = 0; i < blocks->len; i++) {
		struct note_block *b = &g_array_index(blocks, struct note_block, i);
		if (b->kind == NOTE_HEADING) {
			atom_widget *title = atom_label_add(content, b->text);
			if (!title)
				return false;
			atom_style(title, "title");
			atom_label_wrap_set(title, true);
			atom_align(title, ATOM_FILL, ATOM_START);
			if (i + 1 < blocks->len)
				atom_separator_add(content);
		} else if (b->kind == NOTE_PARAGRAPH) {
			atom_widget *p = atom_label_add(content, b->text);
			if (!p)
				return false;
			atom_label_wrap_set(p, true);
			atom_align(p, ATOM_FILL, ATOM_START);
		} else if (b->kind == NOTE_BULLET) {
			guint end = i + 1;
			while (end < blocks->len) {
				struct note_block *nb = &g_array_index(blocks, struct note_block, end);
				if (nb->kind != NOTE_BULLET || nb->group_break)
					break;
				end++;
			}
			guint count = end - i;
			atom_widget *table = atom_table_add(content, 2, count);
			if (!table)
				return false;
			atom_align(table, ATOM_FILL, ATOM_START);
			atom_table_spacing_set(table, 8, 6);
			atom_table_column_expand_set(table, 1, 1);
			for (guint r = 0; r < count; r++) {
				struct note_block *nb = &g_array_index(blocks, struct note_block, i + r);
				atom_widget *c0 = atom_table_cell_add(table, 0, r, 1, 1);
				atom_widget *c1 = atom_table_cell_add(table, 1, r, 1, 1);
				if (!c0 || !c1)
					return false;
				atom_align(c0, ATOM_START, ATOM_START);
				atom_align(c1, ATOM_FILL, ATOM_START);
				atom_widget *glyph = atom_label_add(c0, "\xe2\x80\xa2");
				atom_widget *body = atom_label_add(c1, nb->text);
				if (!glyph || !body)
					return false;
				atom_align(glyph, ATOM_START, ATOM_START);
				atom_label_wrap_set(body, true);
				atom_align(body, ATOM_FILL, ATOM_START);
			}
			i = end - 1;
		}
	}
	return true;
}

bool version_notes_panel(atom_widget *parent)
{
	g_autofree char *text = read_text(notes_path(), NOTES_LIMIT);
	return version_notes_panel_for(parent, installed, display, text);
}

int version_notes_preferred_width(int avail_width, int avail_height)
{
	g_autofree char *text = read_text(notes_path(), NOTES_LIMIT);
	g_autoptr(GArray) blocks = parse_note_blocks(installed, display, text);
	size_t chars = 0;
	guint body_blocks = 0;
	for (guint i = 0; i < blocks->len; i++) {
		struct note_block *b = &g_array_index(blocks, struct note_block, i);
		if (b->kind == NOTE_HEADING)
			continue;
		body_blocks++;
		chars += strlen(b->text);
	}
	int width = NOTES_BASE_W;
	if (chars < 180 && body_blocks <= 2) {
		width = NOTES_COMPACT_W;
	} else {
		if (chars > 900) {
			int extra = (int)((chars - 900) / 4);
			width = MIN(NOTES_MAX_W, NOTES_BASE_W + extra);
		}
		if (avail_height > 0) {
			int chars_per_line = MAX(32, (width - 48) / 8);
			int est_lines = (int)(chars / (size_t)chars_per_line) + (int)body_blocks * 2;
			int est_h = est_lines * 22 + 80;
			if (est_h > avail_height - 40)
				width = NOTES_MAX_W;
		}
	}
	if (avail_width > 0) {
		int cap = avail_width > 64 ? avail_width - 32 : avail_width;
		if (width > cap)
			width = cap;
		if (width < 240 && cap >= 240)
			width = 240;
	}
	return width;
}

char *version_widget_notes(void)
{
	g_autofree char *text = read_text(notes_path(), NOTES_LIMIT);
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
	const char *compositor_version = env_or("TAMLINUX_COMPOSITOR_VERSION", "");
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

void version_widget_settings(dock_json *settings)
{
	dock_json *milestone = NULL;
	dock_json_object_get_ex(settings, "milestoneVersion", &milestone);
	g_free(display);
	display = version_display(installed, dock_json_is_type(milestone, DOCK_JSON_STRING) ?
		dock_json_get_string(milestone) : NULL);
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
	atom_style(button, "flat");
	if (hover) {
		if (!tooltip)
			update_tooltip();
		g_ptr_array_add(hover_buttons, button);
		atom_tooltip_set(button, tooltip);
	}
	return button;
}

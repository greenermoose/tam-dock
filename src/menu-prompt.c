/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "menu-prompt.h"

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <tam.h>
#include <unistd.h>

enum {
	ROW_HEIGHT = 44, CARD_PADDING = 8, CARD_SPACING = 4,
	INPUT_CARD_HEIGHT = 50, SELECT_HEADER_HEIGHT = INPUT_CARD_HEIGHT + CARD_SPACING
};

struct destination {
	int dir, file;
	char *name;
	struct stat directory;
};

struct option {
	char *glyph, *label, *detail, *folded_label, *folded_detail;
};

struct menu_prompt {
	bool input, pending, updating_list;
	int width, max_height, inset, visible_rows;
	char *title;
	struct destination selection, done;
	GPtrArray *options, *matches;
	atom_widget *entry, *list, *left_space, *right_space, *edge_space;
};

static const char *json_text(json_object *value)
{
	if (!json_object_is_type(value, json_type_string))
		return NULL;
	const char *text = json_object_get_string(value);
	size_t len = (size_t)json_object_get_string_len(value);
	return strlen(text) == len && g_utf8_validate(text, len, NULL) ? text : NULL;
}

static const char *field(json_object *object, const char *key)
{
	return json_text(json_object_object_get(object, key));
}

static bool destination_open(struct destination *dest, const char *path, bool done)
{
	if (!path || !g_path_is_absolute(path) || g_str_has_suffix(path, "/"))
		return false;
	g_autofree char *dir = g_path_get_dirname(path);
	dest->name = g_path_get_basename(path);
	if (!strcmp(dest->name, ".") || !strcmp(dest->name, ".."))
		return false;
	dest->dir = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dest->dir < 0 || fstat(dest->dir, &dest->directory) < 0)
		return false;
	struct stat st;
	if (fstatat(dest->dir, dest->name, &st, AT_SYMLINK_NOFOLLOW) < 0)
		return errno == ENOENT && faccessat(dest->dir, ".", W_OK | X_OK, 0) == 0;
	if (done || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
	    st.st_size != 0 || st.st_nlink != 1)
		return false;
	dest->file = openat(dest->dir, dest->name, O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	struct stat opened;
	return dest->file >= 0 && fstat(dest->file, &opened) == 0 &&
		S_ISREG(opened.st_mode) && opened.st_dev == st.st_dev && opened.st_ino == st.st_ino;
}

static bool same_destination(const struct destination *a, const struct destination *b)
{
	return a->directory.st_dev == b->directory.st_dev &&
		a->directory.st_ino == b->directory.st_ino && !strcmp(a->name, b->name);
}

static void destination_free(struct destination *dest)
{
	if (dest->dir >= 0)
		close(dest->dir);
	if (dest->file >= 0)
		close(dest->file);
	g_free(dest->name);
}

static void option_free(void *data)
{
	struct option *row = data;
	g_free(row->glyph);
	g_free(row->label);
	g_free(row->detail);
	g_free(row->folded_label);
	g_free(row->folded_detail);
	g_free(row);
}

static int size_field(json_object *payload, const char *key, int fallback)
{
	json_object *value = json_object_object_get(payload, key);
	if (!json_object_is_type(value, json_type_int))
		return fallback;
	int64_t number = json_object_get_int64(value);
	return number > 0 ? (int)MIN(number, G_MAXINT) : fallback;
}

struct menu_prompt *menu_prompt_new(json_object *payload, const struct menu_prompt *active)
{
	const char *mode = field(payload, "mode");
	if (!mode || (strcmp(mode, "input") && strcmp(mode, "select")))
		return NULL;
	struct menu_prompt *prompt = g_new0(struct menu_prompt, 1);
	prompt->selection.dir = prompt->selection.file = prompt->done.dir = prompt->done.file = -1;
	prompt->input = !strcmp(mode, "input");
	const char *title = field(payload, "prompt");
	prompt->title = g_strdup(title && *title ? title : prompt->input ? "Input" : "Select");
	prompt->width = size_field(payload, "width", 300);
	prompt->max_height = size_field(payload, "maxHeight", 8 * ROW_HEIGHT);
	prompt->options = g_ptr_array_new_with_free_func(option_free);
	prompt->matches = g_ptr_array_new();
	if (!prompt->input) {
		json_object *options = json_object_object_get(payload, "options");
		if (!json_object_is_type(options, json_type_array))
			goto invalid;
		for (size_t i = 0; i < json_object_array_length(options); i++) {
			const char *text = json_text(json_object_array_get_idx(options, i));
			if (!text)
				goto invalid;
			g_auto(GStrv) parts = g_strsplit(text, "\t", 3);
			struct option *row = g_new0(struct option, 1);
			row->glyph = g_strdup(parts[0] && parts[1] ? parts[0] : "");
			row->label = g_strdup(parts[0] && parts[1] ? parts[1] : text);
			row->detail = g_strdup(parts[0] && parts[1] && parts[2] ? parts[2] : "");
			row->folded_label = g_utf8_casefold(row->label, -1);
			row->folded_detail = g_utf8_casefold(row->detail, -1);
			g_ptr_array_add(prompt->options, row);
		}
	}
	if (!destination_open(&prompt->selection, field(payload, "selectionFile"), false) ||
	    !destination_open(&prompt->done, field(payload, "doneFile"), true) ||
	    same_destination(&prompt->selection, &prompt->done))
		goto invalid;
	if (active && (same_destination(&prompt->done, &active->done) ||
	    same_destination(&prompt->done, &active->selection) ||
	    same_destination(&prompt->selection, &active->done) ||
	    same_destination(&prompt->selection, &active->selection)))
		goto invalid;
	return prompt;
invalid:
	menu_prompt_free(prompt);
	return NULL;
}

void menu_prompt_free(struct menu_prompt *prompt)
{
	if (!prompt)
		return;
	destination_free(&prompt->selection);
	destination_free(&prompt->done);
	g_ptr_array_unref(prompt->matches);
	g_ptr_array_unref(prompt->options);
	g_free(prompt->title);
	g_free(prompt);
}

void menu_prompt_finish(struct menu_prompt *prompt, const char *result)
{
	if (!prompt || !prompt->pending)
		return;
	prompt->pending = false;
	if (result) {
		struct destination *dest = &prompt->selection;
		int fd = dest->file >= 0 ? dest->file : openat(dest->dir, dest->name,
			O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		g_autofree char *line = g_strconcat(result, "\n", NULL);
		if (fd < 0 || tam_write_all(fd, line, strlen(line)) < 0) {
			perror("tam-dock: prompt result");
			if (fd >= 0 && ftruncate(fd, 0) < 0)
				perror("tam-dock: clear failed result");
		}
		if (fd >= 0 && fd != dest->file)
			close(fd);
	}
	int done = openat(prompt->done.dir, prompt->done.name,
		O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (done >= 0)
		close(done);
	else
		perror("tam-dock: prompt completion");
}

static void row_build(atom_widget *row, void *data)
{
	(void)data;
	atom_widget *glyph = atom_label_add(row, "");
	atom_widget *col = atom_box_add(row, ATOM_VERTICAL);
	atom_box_padding_set(col, 0);
	atom_box_spacing_set(col, 0);
	atom_expand(col, 1, 0);
	atom_widget *label = atom_label_add(col, "");
	atom_widget *detail = atom_label_add(col, "");
	atom_style(detail, "muted");
	atom_data_set(row, glyph);
	atom_data_set(glyph, label);
	atom_data_set(label, detail);
}

static void row_fill(atom_widget *row, size_t index, void *data)
{
	struct menu_prompt *prompt = data;
	struct option *option = g_ptr_array_index(prompt->matches, index);
	atom_widget *glyph = atom_data_get(row);
	atom_widget *label = atom_data_get(glyph);
	atom_widget *detail = atom_data_get(label);
	atom_label_text_set(glyph, option->glyph);
	atom_visible_set(glyph, *option->glyph != 0);
	atom_label_text_set(label, option->label);
	atom_label_text_set(detail, option->detail);
	atom_visible_set(detail, *option->detail != 0);
}

static void select_index(struct menu_prompt *prompt, size_t index)
{
	prompt->updating_list = true;
	atom_list_selected_set(prompt->list, index);
	prompt->updating_list = false;
}

static void filter_options(atom_widget *entry, void *data)
{
	struct menu_prompt *prompt = data;
	g_autofree char *query = g_utf8_casefold(atom_entry_text_get(entry), -1);
	g_strstrip(query);
	g_ptr_array_set_size(prompt->matches, 0);
	for (guint i = 0; i < prompt->options->len; i++) {
		struct option *row = g_ptr_array_index(prompt->options, i);
		if (strstr(row->folded_label, query) || strstr(row->folded_detail, query))
			g_ptr_array_add(prompt->matches, row);
	}
	prompt->updating_list = true;
	atom_list_count_set(prompt->list, prompt->matches->len);
	select_index(prompt, 0);
}

static void submit(atom_widget *widget, void *data)
{
	struct menu_prompt *prompt = data;
	if (prompt->updating_list)
		return;
	const char *result = atom_entry_text_get(prompt->entry);
	g_autofree char *choice = NULL;
	if (!prompt->input) {
		size_t index = atom_list_selected_get(prompt->list);
		if (index >= prompt->matches->len)
			return;
		struct option *row = g_ptr_array_index(prompt->matches, index);
		choice = *row->detail ? g_strconcat(row->label, "\t", row->detail, NULL) :
			g_strdup(row->label);
		result = choice;
	}
	menu_prompt_finish(prompt, result);
	atom_del(atom_window(widget));
}

static bool prompt_key(atom_widget *win, uint32_t code, unsigned mods,
	const char *keysym, bool pressed, void *data)
{
	(void)keysym;
	struct menu_prompt *prompt = data;
	if (!pressed || mods)
		return false;
	if (code == ATOM_KEY_ENTER || code == ATOM_KEY_KPENTER) {
		submit(win, prompt);
		return true;
	}
	if (prompt->input)
		return false;
	int delta;
	switch (code) {
	case ATOM_KEY_UP: delta = -1; break;
	case ATOM_KEY_DOWN: delta = 1; break;
	case ATOM_KEY_PAGEUP: delta = -prompt->visible_rows; break;
	case ATOM_KEY_PAGEDOWN: delta = prompt->visible_rows; break;
	case ATOM_KEY_HOME:
	case ATOM_KEY_END:
		if (!atom_focused(prompt->list))
			return false;
		if (prompt->matches->len)
			select_index(prompt, code == ATOM_KEY_HOME ? 0 :
				prompt->matches->len - 1u);
		return true;
	default:
		return false;
	}
	int count = (int)prompt->matches->len;
	if (count) {
		size_t index = atom_list_selected_get(prompt->list);
		int selected = index < prompt->matches->len ? (int)index : 0;
		select_index(prompt, (selected + delta % count + count) % count);
	}
	return true;
}

static void prepare_prompt(atom_widget *win, int inner_width, void *data)
{
	struct menu_prompt *prompt = data;
	struct atom_rect size = atom_geometry(win);
	/* The window's known logical padding gives the current buffer scale. */
	int padding = (size.w - inner_width) / 2;
	if (padding <= 0 || inner_width <= 0)
		return;
	int width = (int)((int64_t)inner_width * prompt->inset / padding);
	int height = (int)((int64_t)(size.h - 2 * padding) * prompt->inset / padding);
	int extra_width = MAX(0, width - MAX(100, prompt->width));
	int rows_height = MAX(ROW_HEIGHT, MIN(prompt->max_height,
		(int)prompt->options->len * ROW_HEIGHT));
	int wanted_height = prompt->input ? INPUT_CARD_HEIGHT : rows_height + SELECT_HEADER_HEIGHT;
	int card_height = MIN(height, wanted_height);
	prompt->visible_rows = MAX(1, (card_height - SELECT_HEADER_HEIGHT) / ROW_HEIGHT);
	atom_min_size(prompt->left_space, extra_width / 2, 0);
	atom_min_size(prompt->right_space, extra_width - extra_width / 2, 0);
	atom_min_size(prompt->edge_space, 0, MAX(0, height - card_height));
}

static atom_widget *box(atom_widget *parent, enum atom_orient orientation)
{
	atom_widget *widget = atom_box_add(parent, orientation);
	atom_box_padding_set(widget, 0);
	atom_box_spacing_set(widget, 0);
	atom_style(widget, "dock-prompt-layout");
	return widget;
}

bool menu_prompt_show(struct menu_prompt *prompt, atom_widget *window,
	atom_widget **card, bool bottom, int inset)
{
	prompt->inset = inset;
	prompt->visible_rows = 1;
	atom_widget *row = box(window, ATOM_HORIZONTAL);
	prompt->left_space = box(row, ATOM_VERTICAL);
	atom_widget *col = box(row, ATOM_VERTICAL);
	atom_expand(col, 1, 0);
	prompt->right_space = box(row, ATOM_VERTICAL);
	if (bottom)
		prompt->edge_space = box(col, ATOM_VERTICAL);
	*card = atom_box_add(col, ATOM_VERTICAL);
	if (!bottom)
		prompt->edge_space = box(col, ATOM_VERTICAL);
	if (!row || !col || !*card || !prompt->edge_space ||
	    !prompt->left_space || !prompt->right_space)
		return false;
	atom_expand(row, 1, 1);
	atom_expand(*card, 1, 1);
	atom_style(*card, "card");
	atom_box_padding_set(*card, CARD_PADDING);
	atom_box_spacing_set(*card, CARD_SPACING);
	prompt->entry = atom_entry_add(*card);
	if (!prompt->entry)
		return false;
	atom_entry_placeholder_set(prompt->entry, prompt->title);
	if (!prompt->input) {
		prompt->list = atom_list_add(*card, ROW_HEIGHT, row_build, row_fill, prompt);
		if (!prompt->list || atom_on(prompt->list, ATOM_SELECTED, submit, prompt) != 0 ||
		    atom_on(prompt->entry, ATOM_CHANGED, filter_options, prompt) != 0)
			return false;
		atom_expand(prompt->list, 1, 1);
		filter_options(prompt->entry, prompt);
	}
	atom_win_prepare_layout_set(window, prepare_prompt, prompt);
	atom_win_key_filter_set(window, prompt_key, prompt);
	atom_focus(prompt->entry);
	prompt->pending = true;
	return true;
}

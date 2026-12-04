/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "clipboard-panel.h"
#include "clipboard-history.h"
#include "menu-control.h"

#include <atom/atom.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	CLIP_ROW_HEIGHT = 40,
	CLIP_PREVIEW_HEIGHT = 136,
	CLIP_PREVIEW_TEXT_MAX = 600,
	CLIP_PASTE_POLL_MS = 25,
	CLIP_PASTE_MAX_ATTEMPTS = 14,
};

struct clip_row {
	size_t store_index;
	char *glyph;
	char *label;
};

struct clipboard_panel_ui {
	atom_widget *root;
	atom_widget *window;
	atom_widget *entry;
	atom_widget *count_label;
	atom_widget *confirm_label;
	atom_widget *empty_label;
	atom_widget *list;
	atom_widget *preview_box;
	atom_widget *preview_text;
	atom_widget *preview_canvas;
	void (*close_cb)(void);
	char *target_win_id;
	bool target_is_terminal;
	bool updating_list;
	bool confirming_clear;
	GPtrArray *matches; /* struct clip_row * */
	char *thumb_path;
	GdkPixbuf *thumb_pixbuf;
};

struct pending_paste {
	char *target_win_id;
	bool is_terminal;
	int attempts;
	int timer_id;
};

static struct clipboard_panel_ui *open_panel;
static struct pending_paste pending_paste;

static bool app_id_is_terminal(const char *app_id)
{
	if (!app_id || !*app_id)
		return false;
	static const char *const TERMINALS[] = {
		"Alacritty",
		"kitty",
		"com.mitchellh.ghostty",
		"foot",
		"org.codeberg.dnkl.foot",
		"wezterm",
		"tam-last",
	};
	for (size_t i = 0; i < G_N_ELEMENTS(TERMINALS); i++) {
		if (strcmp(app_id, TERMINALS[i]) == 0)
			return true;
	}
	return g_str_has_prefix(app_id, "org.tamlinux.") || g_str_has_prefix(app_id, "TUI.");
}

static void cancel_pending_paste(void)
{
	if (pending_paste.timer_id) {
		atom_loop_timer_cancel(atom_main_loop(), pending_paste.timer_id);
		pending_paste.timer_id = 0;
	}
	g_clear_pointer(&pending_paste.target_win_id, g_free);
	pending_paste.attempts = 0;
	pending_paste.is_terminal = false;
}

static bool poll_paste_target(void *data)
{
	(void)data;
	pending_paste.attempts++;
	char cur_id[64] = "";
	char cur_app[128] = "";
	bool has_focus = dock_compositor_focused_window(cur_id, sizeof(cur_id),
		cur_app, sizeof(cur_app));

	bool ready = false;
	if (pending_paste.target_win_id && *pending_paste.target_win_id) {
		if (has_focus && strcmp(cur_id, pending_paste.target_win_id) == 0)
			ready = true;
	} else if (has_focus && pending_paste.attempts >= 2) {
		pending_paste.is_terminal = app_id_is_terminal(cur_app);
		ready = true;
	}

	if (ready) {
		dock_compositor_send_key(pending_paste.is_terminal ? "Ctrl+Shift+v" : "Ctrl+v");
		pending_paste.timer_id = 0;
		cancel_pending_paste();
		return false;
	}
	if (pending_paste.attempts >= CLIP_PASTE_MAX_ATTEMPTS) {
		pending_paste.timer_id = 0;
		cancel_pending_paste();
		return false;
	}
	return true;
}

static void schedule_paste_after_close(const char *target_win_id, bool is_terminal)
{
	cancel_pending_paste();
	pending_paste.target_win_id = (target_win_id && *target_win_id)
		? g_strdup(target_win_id) : NULL;
	pending_paste.is_terminal = is_terminal;
	pending_paste.attempts = 0;
	pending_paste.timer_id = atom_loop_timer(atom_main_loop(), CLIP_PASTE_POLL_MS,
		poll_paste_target, NULL);
}

static void clip_row_free(void *data)
{
	struct clip_row *r = data;
	if (!r)
		return;
	g_free(r->glyph);
	g_free(r->label);
	g_free(r);
}

static const struct clip_row *selected_row(struct clipboard_panel_ui *ui)
{
	if (!ui || !ui->matches || ui->matches->len == 0)
		return NULL;
	size_t idx = atom_list_selected_get(ui->list);
	if (idx >= ui->matches->len)
		idx = 0;
	return g_ptr_array_index(ui->matches, idx);
}

static void draw_image_preview(atom_widget *canvas, struct atom_surface *dst,
	struct atom_rect r, void *data)
{
	(void)canvas;
	struct clipboard_panel_ui *ui = data;
	if (!ui || !ui->thumb_pixbuf || !dst || !dst->px || r.w <= 0 || r.h <= 0)
		return;

	int pw = gdk_pixbuf_get_width(ui->thumb_pixbuf);
	int ph = gdk_pixbuf_get_height(ui->thumb_pixbuf);
	if (pw <= 0 || ph <= 0)
		return;

	GdkPixbuf *scaled = NULL;
	GdkPixbuf *src = ui->thumb_pixbuf;
	if (pw > r.w || ph > r.h) {
		double sx = (double)r.w / (double)pw;
		double sy = (double)r.h / (double)ph;
		double s = sx < sy ? sx : sy;
		int nw = MAX(1, (int)(pw * s));
		int nh = MAX(1, (int)(ph * s));
		scaled = gdk_pixbuf_scale_simple(ui->thumb_pixbuf, nw, nh, GDK_INTERP_BILINEAR);
		if (scaled) {
			src = scaled;
			pw = nw;
			ph = nh;
		}
	}

	int ox = r.x + (r.w - pw) / 2;
	int oy = r.y + (r.h - ph) / 2;
	int n_ch = gdk_pixbuf_get_n_channels(src);
	int rowstride = gdk_pixbuf_get_rowstride(src);
	bool has_alpha = gdk_pixbuf_get_has_alpha(src);
	const guchar *pixels = gdk_pixbuf_read_pixels(src);

	for (int y = 0; y < ph; y++) {
		int dy = oy + y;
		if (dy < dst->clip.y || dy >= dst->clip.y + dst->clip.h)
			continue;
		const guchar *srow = pixels + y * rowstride;
		uint32_t *drow = dst->px + (size_t)dy * (size_t)dst->stride;
		for (int x = 0; x < pw; x++) {
			int dx = ox + x;
			if (dx < dst->clip.x || dx >= dst->clip.x + dst->clip.w)
				continue;
			const guchar *sp = srow + x * n_ch;
			uint32_t sr = sp[0], sg = sp[1], sb = sp[2];
			if (!has_alpha || sp[3] == 255) {
				drow[dx] = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
			} else if (sp[3] > 0) {
				uint32_t a = sp[3];
				uint32_t inv = 255u - a;
				uint32_t bg = drow[dx];
				uint32_t br = (bg >> 16) & 0xFFu;
				uint32_t bg_g = (bg >> 8) & 0xFFu;
				uint32_t bb = bg & 0xFFu;
				uint32_t or_ = (sr * a + br * inv) / 255u;
				uint32_t og = (sg * a + bg_g * inv) / 255u;
				uint32_t ob = (sb * a + bb * inv) / 255u;
				drow[dx] = 0xFF000000u | (or_ << 16) | (og << 8) | ob;
			}
		}
	}

	if (scaled)
		g_object_unref(scaled);
}

static void update_preview(struct clipboard_panel_ui *ui)
{
	if (!ui)
		return;
	const struct clip_row *row = selected_row(ui);
	const struct clipboard_entry *e = row
		? clipboard_store_get(clipboard_history_store(), row->store_index)
		: NULL;

	if (!e) {
		atom_visible_set(ui->preview_box, false);
		return;
	}
	atom_visible_set(ui->preview_box, true);

	if (e->kind == CLIPBOARD_IMAGE && e->path) {
		if (g_strcmp0(ui->thumb_path, e->path) != 0) {
			g_clear_pointer(&ui->thumb_path, g_free);
			g_clear_object(&ui->thumb_pixbuf);
			ui->thumb_path = g_strdup(e->path);
			ui->thumb_pixbuf = gdk_pixbuf_new_from_file_at_scale(
				e->path, 560, CLIP_PREVIEW_HEIGHT * 2, TRUE, NULL);
		}
		if (ui->thumb_pixbuf) {
			atom_visible_set(ui->preview_canvas, true);
			atom_visible_set(ui->preview_text, false);
			atom_canvas_redraw(ui->preview_canvas);
			return;
		}
		g_autofree char *meta = clipboard_entry_preview(e);
		atom_label_text_set(ui->preview_text, meta);
		atom_visible_set(ui->preview_canvas, false);
		atom_visible_set(ui->preview_text, true);
		return;
	}

	atom_visible_set(ui->preview_canvas, false);
	atom_visible_set(ui->preview_text, true);
	g_autofree char *full = clipboard_entry_full_text(e);
	size_t len = strlen(full);
	if (len > CLIP_PREVIEW_TEXT_MAX) {
		const char *end = full + CLIP_PREVIEW_TEXT_MAX;
		while (end > full && (*end & 0xC0) == 0x80)
			end--;
		g_autofree char *trunc = g_strndup(full, (gsize)(end - full));
		g_autofree char *with_dots = g_strconcat(trunc, "…", NULL);
		atom_label_text_set(ui->preview_text, with_dots);
	} else {
		atom_label_text_set(ui->preview_text, full);
	}
}

static void row_build(atom_widget *row, void *data)
{
	(void)data;
	atom_widget *glyph = atom_label_add(row, "");
	atom_style(glyph, "muted");
	atom_widget *label = atom_label_add(row, "");
	atom_expand(label, 1, 0);
	atom_data_set(row, glyph);
	atom_data_set(glyph, label);
}

static void row_fill(atom_widget *row, size_t index, void *data)
{
	struct clipboard_panel_ui *ui = data;
	if (!ui || index >= ui->matches->len)
		return;
	struct clip_row *item = g_ptr_array_index(ui->matches, index);
	atom_widget *glyph = atom_data_get(row);
	atom_widget *label = atom_data_get(glyph);
	atom_label_text_set(glyph, item->glyph);
	atom_visible_set(glyph, item->glyph && *item->glyph);
	atom_label_text_set(label, item->label);
}

static void select_index(struct clipboard_panel_ui *ui, size_t index)
{
	if (!ui || !ui->list)
		return;
	ui->updating_list = true;
	atom_list_selected_set(ui->list, index);
	ui->updating_list = false;
	update_preview(ui);
}

static void set_confirm_clear(struct clipboard_panel_ui *ui, bool show)
{
	if (!ui)
		return;
	ui->confirming_clear = show;
	if (show) {
		size_t total = clipboard_store_count(clipboard_history_store());
		g_autofree char *msg = g_strdup_printf(
			"Clear all %zu clipboard items? Press Enter to confirm or Esc to cancel.",
			total);
		atom_label_text_set(ui->confirm_label, msg);
	}
	atom_visible_set(ui->confirm_label, show);
}

static void rebuild_matches(struct clipboard_panel_ui *ui, size_t keep_index)
{
	if (!ui)
		return;
	struct clipboard_store *store = clipboard_history_store();
	size_t total = clipboard_store_count(store);
	const char *raw_query = ui->entry ? atom_entry_text_get(ui->entry) : "";
	g_autofree char *folded = g_utf8_casefold(raw_query ? raw_query : "", -1);
	g_strstrip(folded);

	g_ptr_array_set_size(ui->matches, 0);
	for (size_t i = 0; i < total; i++) {
		const struct clipboard_entry *e = clipboard_store_get(store, i);
		if (!clipboard_entry_matches(e, folded))
			continue;
		struct clip_row *r = g_new0(struct clip_row, 1);
		r->store_index = i;
		if (e->kind == CLIPBOARD_IMAGE)
			r->glyph = g_strdup("󰋩 ");
		else if (clipboard_entry_is_file_list(e))
			r->glyph = g_strdup("󰈔 ");
		else
			r->glyph = g_strdup("");
		r->label = clipboard_entry_preview(e);
		g_ptr_array_add(ui->matches, r);
	}

	g_autofree char *count_txt = (*folded)
		? g_strdup_printf("%u / %zu", ui->matches->len, total)
		: g_strdup_printf("%zu %s", total, total == 1 ? "item" : "items");
	atom_label_text_set(ui->count_label, count_txt);

	bool empty = ui->matches->len == 0;
	atom_visible_set(ui->empty_label, empty);
	if (empty) {
		atom_label_text_set(ui->empty_label,
			total == 0
				? "Clipboard history is empty. Copy text or a screenshot with Meta+C."
				: "No clipboard items match your filter.");
	}
	atom_visible_set(ui->list, !empty);

	ui->updating_list = true;
	atom_list_count_set(ui->list, ui->matches->len);
	ui->updating_list = false;

	if (!empty) {
		size_t target = keep_index < ui->matches->len ? keep_index : ui->matches->len - 1;
		select_index(ui, target);
	} else {
		update_preview(ui);
	}
}

static void on_filter_changed(atom_widget *entry, void *data)
{
	(void)entry;
	struct clipboard_panel_ui *ui = data;
	if (!ui)
		return;
	set_confirm_clear(ui, false);
	rebuild_matches(ui, 0);
}

static void activate_selected(struct clipboard_panel_ui *ui, bool paste_after)
{
	const struct clip_row *row = selected_row(ui);
	if (!row)
		return;
	size_t store_idx = row->store_index;
	g_autofree char *target_id = g_strdup(ui->target_win_id);
	bool is_term = ui->target_is_terminal;
	void (*close_cb)(void) = ui->close_cb;

	if (!clipboard_history_copy_entry(store_idx))
		return;
	if (close_cb)
		close_cb();
	if (paste_after)
		schedule_paste_after_close(target_id, is_term);
}

static void on_list_selected(atom_widget *list, void *data)
{
	(void)list;
	struct clipboard_panel_ui *ui = data;
	if (!ui || ui->updating_list)
		return;
	activate_selected(ui, true);
}

static bool on_panel_key(atom_widget *win, uint32_t code, unsigned mods,
	const char *keysym, bool pressed, void *data)
{
	(void)win;
	(void)keysym;
	struct clipboard_panel_ui *ui = data;
	if (!pressed || !ui)
		return false;

	if (code == ATOM_KEY_ESC && mods == 0) {
		if (ui->confirming_clear) {
			set_confirm_clear(ui, false);
			return true;
		}
		const char *txt = atom_entry_text_get(ui->entry);
		if (txt && *txt) {
			atom_entry_text_set(ui->entry, "");
			rebuild_matches(ui, 0);
			return true;
		}
		if (ui->close_cb)
			ui->close_cb();
		return true;
	}

	if (ui->confirming_clear) {
		if ((code == ATOM_KEY_ENTER || code == ATOM_KEY_KPENTER) && mods == 0) {
			struct clipboard_store *store = clipboard_history_store();
			clipboard_store_clear(store);
			clipboard_store_save(store);
			set_confirm_clear(ui, false);
			rebuild_matches(ui, 0);
			return true;
		}
		return false;
	}

	if (code == ATOM_KEY_ENTER || code == ATOM_KEY_KPENTER) {
		if (mods == 0) {
			activate_selected(ui, true);
			return true;
		}
		if (mods == ATOM_MOD_SHIFT) {
			activate_selected(ui, false);
			return true;
		}
		if (mods == ATOM_MOD_ALT) {
			const struct clip_row *row = selected_row(ui);
			if (row) {
				size_t idx = row->store_index;
				void (*close_cb)(void) = ui->close_cb;
				clipboard_history_open_entry(idx);
				if (close_cb)
					close_cb();
			}
			return true;
		}
		return false;
	}

	if (code == ATOM_KEY_DELETE) {
		if (mods == ATOM_MOD_SHIFT) {
			if (clipboard_store_count(clipboard_history_store()) > 0)
				set_confirm_clear(ui, true);
			return true;
		}
		if (mods == 0) {
			const struct clip_row *row = selected_row(ui);
			if (row) {
				size_t list_idx = atom_list_selected_get(ui->list);
				struct clipboard_store *store = clipboard_history_store();
				if (clipboard_store_remove(store, row->store_index)) {
					clipboard_store_save(store);
					rebuild_matches(ui, list_idx);
				}
			}
			return true;
		}
		return false;
	}

	if (mods != 0 || ui->matches->len == 0)
		return false;

	int count = (int)ui->matches->len;
	size_t cur = atom_list_selected_get(ui->list);
	int selected = cur < ui->matches->len ? (int)cur : 0;
	switch (code) {
	case ATOM_KEY_UP:
		select_index(ui, (size_t)((selected - 1 + count) % count));
		return true;
	case ATOM_KEY_DOWN:
		select_index(ui, (size_t)((selected + 1) % count));
		return true;
	case ATOM_KEY_PAGEUP:
		select_index(ui, (size_t)MAX(0, selected - 6));
		return true;
	case ATOM_KEY_PAGEDOWN:
		select_index(ui, (size_t)MIN(count - 1, selected + 6));
		return true;
	case ATOM_KEY_HOME:
		if (!atom_focused(ui->entry) || *(atom_entry_text_get(ui->entry)) == '\0') {
			select_index(ui, 0);
			return true;
		}
		return false;
	case ATOM_KEY_END:
		if (!atom_focused(ui->entry) || *(atom_entry_text_get(ui->entry)) == '\0') {
			select_index(ui, (size_t)(count - 1));
			return true;
		}
		return false;
	default:
		return false;
	}
}

void clipboard_panel_close(void)
{
	if (!open_panel)
		return;
	struct clipboard_panel_ui *ui = open_panel;
	open_panel = NULL;
	g_clear_pointer(&ui->target_win_id, g_free);
	g_clear_pointer(&ui->thumb_path, g_free);
	g_clear_object(&ui->thumb_pixbuf);
	if (ui->matches)
		g_ptr_array_unref(ui->matches);
	g_free(ui);
}

void clipboard_panel_refresh(void)
{
	if (!open_panel)
		return;
	size_t cur = atom_list_selected_get(open_panel->list);
	rebuild_matches(open_panel, cur);
}

void clipboard_panel_shutdown(void)
{
	clipboard_panel_close();
	cancel_pending_paste();
}

bool clipboard_panel_show(atom_widget *parent, atom_widget *window,
	void (*close_cb)(void), const char *target_win_id, const char *target_app_id)
{
	clipboard_panel_close();
	struct clipboard_panel_ui *ui = g_new0(struct clipboard_panel_ui, 1);
	ui->window = window;
	ui->close_cb = close_cb;
	ui->target_win_id = (target_win_id && *target_win_id) ? g_strdup(target_win_id) : NULL;
	ui->target_is_terminal = app_id_is_terminal(target_app_id);
	ui->matches = g_ptr_array_new_with_free_func(clip_row_free);

	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root) {
		g_ptr_array_unref(ui->matches);
		g_free(ui->target_win_id);
		g_free(ui);
		return false;
	}
	ui->root = root;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 12);
	atom_box_spacing_set(root, 8);

	/* Header: title + item count */
	atom_widget *hdr = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 8);
	atom_widget *title = atom_label_add(hdr, "Clipboard");
	atom_expand(title, 1, 0);
	ui->count_label = atom_label_add(hdr, "");
	atom_style(ui->count_label, "muted");

	/* Search input */
	ui->entry = atom_entry_add(root);
	if (!ui->entry || atom_on(ui->entry, ATOM_CHANGED, on_filter_changed, ui) != 0) {
		open_panel = ui;
		clipboard_panel_close();
		return false;
	}
	atom_entry_placeholder_set(ui->entry, "Search clipboard history…");

	/* Inline clear-confirmation banner (hidden until Shift+Delete) */
	ui->confirm_label = atom_label_add(root, "");
	atom_label_wrap_set(ui->confirm_label, true);
	atom_visible_set(ui->confirm_label, false);

	/* Empty state message */
	ui->empty_label = atom_label_add(root, "");
	atom_style(ui->empty_label, "muted");
	atom_label_wrap_set(ui->empty_label, true);
	atom_visible_set(ui->empty_label, false);

	/* Scrollable history list */
	ui->list = atom_list_add(root, CLIP_ROW_HEIGHT, row_build, row_fill, ui);
	if (!ui->list || atom_on(ui->list, ATOM_SELECTED, on_list_selected, ui) != 0) {
		open_panel = ui;
		clipboard_panel_close();
		return false;
	}
	atom_expand(ui->list, 1, 1);

	/* Preview box */
	ui->preview_box = atom_box_add(root, ATOM_VERTICAL);
	atom_style(ui->preview_box, "panel");
	atom_box_padding_set(ui->preview_box, 8);
	atom_min_size(ui->preview_box, 0, CLIP_PREVIEW_HEIGHT);

	ui->preview_text = atom_label_add(ui->preview_box, "");
	atom_label_wrap_set(ui->preview_text, true);
	atom_style(ui->preview_text, "muted");

	ui->preview_canvas = atom_canvas_add(ui->preview_box, draw_image_preview, ui);
	atom_min_size(ui->preview_canvas, 0, CLIP_PREVIEW_HEIGHT - 16);
	atom_expand(ui->preview_canvas, 1, 1);
	atom_visible_set(ui->preview_canvas, false);

	/* Footer shortcut hints */
	atom_widget *footer = atom_label_add(root,
		"Enter Paste  ·  Shift+Enter Copy  ·  Alt+Enter Open  ·  Del Remove  ·  Shift+Del Clear");
	atom_style(footer, "muted");

	open_panel = ui;
	atom_win_key_filter_set(window, on_panel_key, ui);
	rebuild_matches(ui, 0);
	atom_focus(ui->entry);
	return true;
}

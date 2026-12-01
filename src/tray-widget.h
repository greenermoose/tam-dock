/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_TRAY_WIDGET_H
#define DOCK_TRAY_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>
#include <stddef.h>

#define TRAY_ID "tamlinux.tray"
/* Nerd Font tray glyph for the Overflow tile. The bar itself draws live
 * item icons on a canvas. Seat proofs check input, not glyphs. */
#define TRAY_GLYPH "\xf3\xb0\xad\xb7"

/* Popup actions the bar canvas needs from main.c. The anchor x is in
 * logical window pixels; main.c owns the bar geometry. */
struct tray_actions {
	void *dock;
	bool (*popup)(void *dock, atom_widget *anchor, int x);
	void (*show_panel)(void *dock);
	void (*show_menu)(void *dock, size_t index);
};

void tray_start(void (*changed)(void));
void tray_stop(void);
void tray_update(json_object *settings, json_object *layout, bool enabled);
bool tray_visible(void);
const char *tray_label(void);
const char *tray_tooltip(void);
void tray_refresh(void);
/* Pin and hide toggles. Persist through main.c save; returns false when
 * the id is unknown. */
bool tray_toggle_pin(const char *id);
bool tray_toggle_hide(const char *id);
bool tray_save_settings(const char *path, json_object *doc,
	json_object *values);
json_object *tray_settings_values(void);
/* Bar canvas showing pinned icons plus a drawer chevron. Input is handled
 * inside through actions; main.c only creates and syncs it. */
atom_widget *tray_bar_add(atom_widget *row, const struct tray_actions *actions);
void tray_bar_sync(atom_widget *canvas);
bool tray_panel(atom_widget *parent, void (*close_cb)(void));
bool tray_menu_panel(atom_widget *parent, void (*close_cb)(void), size_t index);

#endif

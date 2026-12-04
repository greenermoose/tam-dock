/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CLIPBOARD_PANEL_H
#define CLIPBOARD_PANEL_H

#include <atom/atom.h>
#include <stdbool.h>

#define CLIPBOARD_PANEL_ID "tamlinux.clipboard"

bool clipboard_panel_show(atom_widget *parent, atom_widget *window,
	void (*close_cb)(void), const char *target_win_id, const char *target_app_id);
void clipboard_panel_close(void);
void clipboard_panel_refresh(void);
void clipboard_panel_shutdown(void);

#endif

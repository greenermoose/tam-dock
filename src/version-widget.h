/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_VERSION_WIDGET_H
#define DOCK_VERSION_WIDGET_H

#include <atom/atom.h>
#include "dock-json.h"

void version_widget_start(void);
void version_widget_stop(void);
void version_widget_settings(dock_json *settings);
void version_widget_refresh(void);
atom_widget *version_widget_add(atom_widget *parent, atom_cb action, void *data,
	bool hover);
char *version_widget_notes(void);
bool version_notes_panel(atom_widget *parent);
int version_notes_preferred_width(int avail_width, int avail_height);

/* Owned strings for the display version and validated notes or fallback. */
char *version_display(const char *installed, const char *milestone);
char *version_notes(const char *installed, const char *display, const char *text);
bool version_notes_panel_for(atom_widget *parent, const char *installed,
	const char *display, const char *text);

#endif

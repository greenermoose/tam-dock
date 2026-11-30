/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_VERSION_WIDGET_H
#define DOCK_VERSION_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>

void version_widget_start(void);
void version_widget_stop(void);
void version_widget_settings(json_object *settings);
void version_widget_refresh(void);
atom_widget *version_widget_add(atom_widget *parent, atom_cb action, void *data,
	bool hover);
char *version_widget_notes(void);

/* Owned strings for the display version and validated notes or fallback. */
char *version_display(const char *installed, const char *milestone);
char *version_notes(const char *installed, const char *display, const char *text);

#endif

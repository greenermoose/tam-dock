/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_KEYBOARD_WIDGET_H
#define DOCK_KEYBOARD_WIDGET_H

#include <atom/atom.h>

#define KEYBOARD_LAYOUT_ID "tamlinux.keyboard-layout"
#define KEYBOARD_EXPLORER_ID "fred.keyboard"

atom_widget *keyboard_layout_add(atom_widget *parent, bool overflow);
bool keyboard_layout_visible(void);
void keyboard_layout_update(void);
void keyboard_layout_stop(void);

#endif

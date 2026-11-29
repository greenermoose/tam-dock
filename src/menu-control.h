/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_CONTROL_H
#define DOCK_MENU_CONTROL_H

#include <stdbool.h>

/* The callback receives a canonical route and an output name, or "" if
 * the compositor could not identify the initiating output. */
const char *dock_menu_route(const char *name);
int dock_menu_send(const char *route);
bool dock_menu_listen(bool (*toggle)(const char *, const char *));
void dock_menu_stop(void);

#endif

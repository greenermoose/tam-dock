/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_CONTROL_H
#define DOCK_MENU_CONTROL_H

#include <stdbool.h>

/* The listener gets a route plus the focused and pointer output names. */
bool dock_menu_route_valid(const char *name);
int dock_menu_send(const char *route);
bool dock_menu_listen(bool (*toggle)(const char *, const char *, const char *));
void dock_menu_stop(void);

#endif

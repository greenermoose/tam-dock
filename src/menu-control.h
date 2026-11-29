/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_CONTROL_H
#define DOCK_MENU_CONTROL_H

#include <stdbool.h>
#include <json-c/json.h>

/* The listener gets a route plus the focused and pointer output names. */
bool dock_menu_route_valid(const char *name);
int dock_menu_send(const char *route);
int dock_menu_send_prompt(const char *payload);
int dock_menu_send_close(void);
bool dock_menu_listen(bool (*toggle)(const char *, const char *, const char *),
	bool (*open_prompt)(json_object *, const char *), void (*close_menu)(void));
void dock_menu_stop(void);

#endif

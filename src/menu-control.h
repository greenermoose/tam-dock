/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_CONTROL_H
#define DOCK_MENU_CONTROL_H

#include "dock-json.h"
#include <stdbool.h>
#include <stddef.h>

typedef bool (*dock_menu_cb)(const char *verb, const char *route,
	const char *focused, const char *pointer, char *reply, size_t reply_size);
typedef bool (*dock_shell_cb)(const char *focused, int argc,
	const char *const *argv, char *reply, size_t reply_size);

bool dock_menu_route_valid(const char *name);
int dock_menu_send(const char *route);
int dock_menu_send_verb(const char *verb, const char *route);
int dock_menu_send_prompt(const char *payload);
int dock_menu_send_close(void);
int dock_shell_send(int argc, char **argv);
bool dock_menu_listen(dock_menu_cb menu_cmd,
	bool (*open_prompt)(dock_json *, const char *),
	void (*close_menu)(void), dock_shell_cb shell_cmd);
void dock_menu_stop(void);
/* A NULL output signals session lock or loss of the event stream. */
void dock_desktop_start(void (*click)(const char *output, int x, int y), void (*changed)(void));
void dock_desktop_stop(void);

/* Query the focused tam-pane window and dispatch a key combo via TAM_PANE_SOCKET. */
bool dock_compositor_focused_window(char *id_out, size_t id_size, char *app_out, size_t app_size);
bool dock_compositor_send_key(const char *combo);

#endif

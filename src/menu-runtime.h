/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_RUNTIME_H
#define DOCK_MENU_RUNTIME_H

#include "dock-json.h"
#include <stdbool.h>

void menu_runtime_start(void (*changed)(void));
void menu_runtime_stop(void);
void menu_runtime_catalog(dock_json *rows);
void menu_runtime_evaluate(void);
void menu_runtime_provider(const char *name, bool refresh);
dock_json *menu_runtime_provider_rows(const char *name);
dock_json *menu_runtime_guards(void);
bool menu_runtime_checked(const char *id);
#endif

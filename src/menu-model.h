/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_MODEL_H
#define DOCK_MENU_MODEL_H

#include <stdbool.h>
#include "dock-json.h"

struct menu_model;
struct menu_model *menu_model_new(const char *defaults, const char *extension);
void menu_model_free(struct menu_model *model);
bool menu_model_refresh(struct menu_model *model);
dock_json *menu_model_rows(const struct menu_model *model);
dock_json *menu_member(dock_json *object, const char *key);
const char *menu_string(dock_json *object, const char *key);
const char *menu_resolve(dock_json *rows, const char *input);
bool menu_descendant(dock_json *rows, const char *id, const char *parent);
bool menu_matches(dock_json *row, const char *id, const char *label, const char *query);
bool menu_visible(dock_json *rows, dock_json *guards, const char *id);
#endif

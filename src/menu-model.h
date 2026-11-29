/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_MODEL_H
#define DOCK_MENU_MODEL_H

#include <stdbool.h>
#include <json-c/json.h>

struct menu_model;
struct menu_model *menu_model_new(const char *defaults, const char *extension);
void menu_model_free(struct menu_model *model);
bool menu_model_refresh(struct menu_model *model);
json_object *menu_model_rows(const struct menu_model *model);
json_object *menu_member(json_object *object, const char *key);
const char *menu_string(json_object *object, const char *key);
const char *menu_resolve(json_object *rows, const char *input);
bool menu_descendant(json_object *rows, const char *id, const char *parent);
bool menu_matches(json_object *row, const char *id, const char *label, const char *query);
bool menu_visible(json_object *rows, json_object *guards, const char *id);
#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MENU_PROMPT_H
#define DOCK_MENU_PROMPT_H

#include <atom/atom.h>
#include <json-c/json.h>

struct menu_prompt;
struct menu_prompt *menu_prompt_new(json_object *payload, const struct menu_prompt *active);
void menu_prompt_free(struct menu_prompt *prompt);
bool menu_prompt_show(struct menu_prompt *prompt, atom_widget *window,
	atom_widget **card, bool bottom, int inset);
/* Finish only a successfully opened prompt. NULL means cancellation. */
void menu_prompt_finish(struct menu_prompt *prompt, const char *result);

#endif

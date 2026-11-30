/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "menu-runtime.h"
#include "menu-model.h"

#include <atom/atom.h>
#include <glib.h>
#include <tam.h>

#include <string.h>

enum { CAPTURE_LIMIT = 262144, DEADLINE_MS = 5000, MAX_PROVIDER_ROWS = 2048 };

struct provider {
	const char *name, *script, *setter;
	json_object *rows;
	bool wanted, loaded;
};

static struct provider providers[] = {
	{
		.name = "fonts",
		.script = "current=$(tam-font-current 2>/dev/null); tam-font-list | "
		"while IFS= read -r font; do [[ -z $font ]] || "
		"printf '%s\\t%s\\t%s\\n' \"$font\" \"$font\" \"$current\"; done; "
		"exit \"${PIPESTATUS[0]}\"",
		.setter = "tam-font-set "
	},
	{
		.name = "text-sizes",
		.script = "current=$(tam-display-text-size 2>/dev/null | "
		"sed -n 's/^text size: \\([0-9]*\\).*/\\1/p'); "
		"for size in {9..20}; do printf '%s px\\t%s\\t%s\\n' "
		"\"$size\" \"$size\" \"$current\"; done; "
		"printf 'Reset to default (12 px)\\treset\\t%s\\n' \"$current\"",
		.setter = "tam-display-text-size "
	}
};

static tam_loop_t *process_loop;
static tam_exec_proc_t *job;
static int timer;
static json_object *catalog, *guards, *checked;
static bool guards_wanted;
static size_t guard_count;
static void (*notify_changed)(void);

static struct provider *find_provider(const char *name)
{
	for (size_t i = 0; i < G_N_ELEMENTS(providers); i++)
		if (!strcmp(providers[i].name, name))
			return &providers[i];
	return NULL;
}

static void release_results(void)
{
	g_clear_pointer(&guards, json_object_put);
	g_clear_pointer(&checked, json_object_put);
	for (size_t i = 0; i < G_N_ELEMENTS(providers); i++) {
		struct provider *provider = &providers[i];
		g_clear_pointer(&provider->rows, json_object_put);
		provider->wanted = provider->loaded = false;
	}
}

static void cancel_job(void)
{
	if (job)
		tam_exec_finish(job);
	job = NULL;
	if (timer)
		atom_loop_timer_cancel(atom_main_loop(), timer);
	timer = 0;
}

void menu_runtime_start(void (*changed)(void))
{
	process_loop = tam_loop_new();
	notify_changed = changed;
}

void menu_runtime_stop(void)
{
	cancel_job();
	tam_loop_free(process_loop);
	process_loop = NULL;
	catalog = NULL;
	release_results();
}

static bool good_read(const tam_exec_result_t *result)
{
	return !result->error && !result->exit_code && !result->timed_out &&
		!result->truncated && result->stdout_buf &&
		!memchr(result->stdout_buf, 0, result->stdout_len) &&
		g_utf8_validate(result->stdout_buf, result->stdout_len, NULL);
}

static void finish_job(void)
{
	tam_exec_finish(job);
	job = NULL;
}

static void guards_done(tam_exec_result_t *result, void *data)
{
	(void)data;
	finish_job();
	if (!good_read(result))
		return;
	json_object *next_when = json_object_new_object();
	json_object *next_checked = json_object_new_object();
	g_auto(GStrv) lines = g_strsplit(result->stdout_buf, "\n", -1);
	size_t count = 0;
	for (size_t i = 0; lines[i] && *lines[i]; i++) {
		g_auto(GStrv) columns = g_strsplit(lines[i], "\t", 0);
		if (g_strv_length(columns) != 3 ||
		    (strcmp(columns[2], "0") && strcmp(columns[2], "1")))
			break;
		bool when = strcmp(columns[1], "when") == 0;
		if (!when && strcmp(columns[1], "checked") != 0)
			break;
		json_object *dest = when ? next_when : next_checked;
		if (!*menu_string(menu_member(catalog, columns[0]), columns[1]) ||
		    menu_member(dest, columns[0]))
			break;
		json_object_object_add(dest, columns[0], json_object_new_boolean(columns[2][0] == '1'));
		count++;
	}
	if (count == guard_count) {
		json_object_put(guards);
		json_object_put(checked);
		guards = next_when;
		checked = next_checked;
		notify_changed();
	} else {
		json_object_put(next_when);
		json_object_put(next_checked);
	}
}

static bool valid_size(const char *value)
{
	return !strcmp(value, "reset") || !strcmp(value, "9") || !strcmp(value, "20") ||
		(strlen(value) == 2 && value[0] == '1' && g_ascii_isdigit(value[1]));
}

static void provider_done(tam_exec_result_t *result, void *data)
{
	struct provider *provider = data;
	finish_job();
	if (!good_read(result))
		return;
	json_object *rows = json_object_new_array();
	g_auto(GStrv) lines = g_strsplit(result->stdout_buf, "\n", -1);
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	bool sizes = !strcmp(provider->name, "text-sizes");
	for (size_t i = 0; lines[i] && i < MAX_PROVIDER_ROWS; i++) {
		g_auto(GStrv) columns = g_strsplit(lines[i], "\t", 0);
		if (g_strv_length(columns) != 3 || !*columns[0] || !*columns[1] ||
		    (sizes && !valid_size(columns[1])) || g_hash_table_contains(seen, columns[1]))
			continue;
		g_autofree char *value = g_shell_quote(columns[1]);
		g_autofree char *action = g_strconcat(provider->setter, value,
			sizes ? " || tam-notification-send 'Text size could not be changed; see the settings recovery journal.'" : "",
			NULL);
		json_object *row = json_object_new_object();
		json_object_object_add(row, "label", json_object_new_string(columns[0]));
		json_object_object_add(row, "action", json_object_new_string(action));
		json_object_object_add(row, "value", json_object_new_string(columns[1]));
		json_object_object_add(row, "checked", json_object_new_boolean(!strcmp(columns[1], columns[2])));
		json_object_array_add(rows, row);
		g_hash_table_add(seen, (void *)menu_string(row, "value"));
	}
	json_object_put(provider->rows);
	provider->rows = rows;
	notify_changed();
}

static void launch(const char *script, tam_exec_done_fn done, void *data)
{
	const char *argv[] = {"/usr/bin/bash", "-l", "-s", NULL};
	tam_exec_opts_t opts = {
		.timeout_ms = DEADLINE_MS, .input = script, .input_len = strlen(script),
		.max_output = CAPTURE_LIMIT
	};
	job = tam_exec_start(process_loop, argv, &opts, done, data);
}

static void launch_guards(void)
{
	GString *script = g_string_new(NULL);
	guard_count = 0;
	json_object_object_foreach(catalog, id, row) {
		const char *const fields[] = {"when", "checked"};
		for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
			const char *expression = menu_string(row, fields[i]);
			if (!*expression)
				continue;
			g_autofree char *quoted = g_shell_quote(expression);
			g_string_append_printf(script,
				"if ( eval %s ) >/dev/null 2>&1; then result=1; else result=0; fi\n"
				"printf '%%s\\t%%s\\t%%s\\n' '%s' '%s' \"$result\"\n",
				quoted, id, fields[i]);
			guard_count++;
		}
	}
	if (guard_count)
		launch(script->str, guards_done, NULL);
	g_string_free(script, TRUE);
}

static bool advance_jobs(void *data)
{
	(void)data;
	if (job)
		tam_loop_iterate(process_loop, 0);
	if (job)
		return true;
	if (guards_wanted) {
		guards_wanted = false;
		launch_guards();
	}
	for (size_t i = 0; !job && i < G_N_ELEMENTS(providers); i++) {
		struct provider *provider = &providers[i];
		if (!provider->wanted)
			continue;
		provider->wanted = false;
		launch(provider->script, provider_done, provider);
		if (job)
			provider->loaded = true;
	}
	if (job)
		return true;
	timer = 0;
	return false;
}

static void schedule(void)
{
	if (process_loop && !timer)
		timer = atom_loop_timer(atom_main_loop(), 20, advance_jobs, NULL);
}

void menu_runtime_catalog(json_object *rows)
{
	cancel_job();
	release_results();
	catalog = rows;
	guards_wanted = false;
	menu_runtime_evaluate();
}

void menu_runtime_evaluate(void)
{
	if (catalog) {
		guards_wanted = true;
		schedule();
	}
}

void menu_runtime_provider(const char *name, bool refresh)
{
	struct provider *provider = find_provider(name);
	if (provider && (!provider->loaded || refresh)) {
		provider->wanted = true;
		schedule();
	}
}

json_object *menu_runtime_provider_rows(const char *name)
{
	struct provider *provider = find_provider(name);
	return provider ? provider->rows : NULL;
}

json_object *menu_runtime_guards(void)
{
	return guards;
}

bool menu_runtime_checked(const char *id)
{
	json_object *value = menu_member(checked, id);
	return value && json_object_get_boolean(value);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "keyboard-widget.h"

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <tam.h>
#include <unistd.h>

enum { IPC_LIMIT = 65536, BRIEFS_LIMIT = 512 * 1024, MAX_EVENT = 4096 };
static GList *bar_buttons, *overflow_buttons;
static GHashTable *briefs;
static char *active_layout;
static tam_exec_proc_t *reading, *switching, *listing;
static bool want_read, briefs_started;
static gint64 next_read, next_subscribe;
static GPid subscriber;
static int event_fd = -1;
static GString *event_input;

static bool typed_device(const char *name)
{
	if (!*name)
		return false;
	g_autofree char *normalized = g_ascii_strdown(name, -1);
	g_strdelimit(normalized, " _", '-');
	const char *prefixes[] = {"hl-virtual-keyboard", "virtual-keyboard", "power-button",
		"sleep-button", "lid-switch", "video-bus"};
	for (size_t i = 0; i < G_N_ELEMENTS(prefixes); i++)
		if (g_str_has_prefix(normalized, prefixes[i]))
			return false;
	return true;
}

/* tam-pane msg strips OK/END from a successful snapshot. */
static char *parse_keyboards(const char *text)
{
	if (*text && !g_str_has_suffix(text, "\n"))
		return NULL;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	g_autofree char *description = NULL;
	guint64 highest = 0;
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i] && !lines[i + 1])
			break;
		g_auto(GStrv) fields = g_strsplit(lines[i], "\t", -1);
		if (strcmp(fields[0], "keyboard"))
			return NULL;
		const char *name = NULL, *layout = NULL, *keymap = NULL, *index = NULL;
		for (size_t j = 1; fields[j]; j++) {
			if (g_str_has_prefix(fields[j], "name="))
				name = fields[j] + 5;
			else if (g_str_has_prefix(fields[j], "layout="))
				layout = fields[j] + 7;
			else if (g_str_has_prefix(fields[j], "active_keymap="))
				keymap = fields[j] + 14;
			else if (g_str_has_prefix(fields[j], "active_layout_index="))
				index = fields[j] + 20;
		}
		guint64 group;
		if (!name || !layout || !keymap || !index ||
		    !g_ascii_string_to_unsigned(index, 10, 0, G_MAXUINT32, &group, NULL))
			return NULL;
		if (!*keymap || !typed_device(name) || (description && group <= highest))
			continue;
		/* The full description can itself contain a comma. A single
		 * layout's list is exactly its active description. */
		g_free(description);
		description = g_strdup(strcmp(layout, keymap) && strchr(layout, ',') ? keymap : "");
		highest = group;
	}
	if (!description || !*description)
		return NULL;
	g_autofree char *decoded = g_strcompress(description);
	g_strdelimit(decoded, "\t\r\n", ' ');
	return g_utf8_make_valid(decoded, -1);
}

static GHashTable *parse_briefs(const char *text)
{
	GHashTable *result = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	const char *brief = NULL;
	bool layout = false;
	for (size_t i = 0; lines[i]; i++) {
		const char *line = lines[i];
		if (g_str_has_prefix(line, "- ")) {
			layout = g_str_has_prefix(line, "- layout: ");
			brief = NULL;
		} else if (layout && g_str_has_prefix(line, "  brief: ")) {
			brief = line + 9;
		} else if (brief && g_str_has_prefix(line, "  description: ")) {
			g_autofree char *value = g_strdup(brief);
			g_strdelimit(value, "'", ' ');
			g_strstrip(value);
			if (*value)
				g_hash_table_replace(result, g_strdup(line + 15), g_steal_pointer(&value));
			brief = NULL;
		}
	}
	return result;
}

static char *short_label(const char *description)
{
	const char *brief = briefs ? g_hash_table_lookup(briefs, description) : NULL;
	const char *source = brief ? brief : description;
	g_autofree char *first = g_strndup(source, strcspn(source, brief ? "-" : " \t"));
	g_autofree char *upper = g_utf8_strup(first, -1);
	return g_utf8_substring(upper, 0, MIN(3, g_utf8_strlen(upper, -1)));
}

bool keyboard_layout_visible(void)
{
	return active_layout && *active_layout;
}

static void sync_buttons(GList *buttons, bool overflow)
{
	bool visible = keyboard_layout_visible();
	g_autofree char *short_name = visible && !overflow ? short_label(active_layout) : NULL;
	g_autofree char *action = visible && overflow ?
		g_strconcat("Switch layout · ", active_layout, NULL) : NULL;
	for (GList *item = buttons; item; item = item->next) {
		atom_widget *button = item->data;
		if (visible) {
			atom_button_text_set(button, overflow ? action : short_name);
			atom_tooltip_set(button, active_layout);
		}
		atom_visible_set(button, visible);
	}
}

static void set_layout(char *layout)
{
	if (g_strcmp0(active_layout, layout) == 0) {
		g_free(layout);
		return;
	}
	g_free(active_layout);
	active_layout = layout;
	sync_buttons(bar_buttons, false);
	sync_buttons(overflow_buttons, true);
}

static const char *response(tam_exec_result_t *result)
{
	if (result->exit_code || result->error || result->timed_out || result->truncated ||
	    (result->stdout_buf && memchr(result->stdout_buf, 0, result->stdout_len)))
		return NULL;
	return result->stdout_buf ? result->stdout_buf : "";
}

static void read_done(tam_exec_result_t *result, void *data)
{
	(void)data;
	tam_exec_finish(reading);
	reading = NULL;
	const char *text = response(result);
	if (!switching)
		set_layout(text ? parse_keyboards(text) : NULL);
}

static void briefs_done(tam_exec_result_t *result, void *data)
{
	(void)data;
	tam_exec_finish(listing);
	listing = NULL;
	const char *text = response(result);
	if (text && g_utf8_validate(text, -1, NULL)) {
		briefs = parse_briefs(text);
		sync_buttons(bar_buttons, false);
	}
}

static void read_layout(void)
{
	if (!bar_buttons || reading || switching || !want_read)
		return;
	want_read = false;
	const char *argv[] = {"tam-pane", "msg", "keyboards", NULL};
	tam_exec_opts_t opts = {.timeout_ms = 2500, .max_output = IPC_LIMIT};
	reading = tam_exec_start(atom_main_loop(), argv, &opts, read_done, NULL);
	if (!reading)
		set_layout(NULL);
}


static void switch_done(tam_exec_result_t *result, void *data)
{
	(void)result;
	(void)data;
	tam_exec_finish(switching);
	switching = NULL;
	want_read = true;
	read_layout();
}

static void cycle(atom_widget *button, void *unused)
{
	(void)unused;
	if (!keyboard_layout_visible() || switching)
		return;
	if (reading) {
		tam_exec_finish(reading);
		reading = NULL;
	}
	/* tam-pane switches the seat's XKB group. The optional device
	 * argument only checks that a named device is still present. */
	const char *argv[] = {"tam-pane", "msg", "dispatch", "keyboard", "next", NULL};
	tam_exec_opts_t opts = {.timeout_ms = 2500, .max_output = IPC_LIMIT};
	switching = tam_exec_start(atom_main_loop(), argv, &opts, switch_done, NULL);
	if (!switching) {
		atom_tooltip_show(button, "Could not switch keyboard layout");
		want_read = true;
		read_layout();
	}
}

static void close_event_pipe(void)
{
	if (event_fd >= 0) {
		atom_loop_unwatch(atom_main_loop(), event_fd);
		close(event_fd);
		event_fd = -1;
	}
	if (event_input) {
		g_string_free(event_input, true);
		event_input = NULL;
	}
}

static void subscriber_exited(pid_t pid, int status, void *unused)
{
	(void)status;
	(void)unused;
	g_spawn_close_pid(pid);
	subscriber = 0;
	close_event_pipe();
	next_subscribe = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	want_read = true;
}

static void read_events(int fd, unsigned events, void *unused)
{
	(void)events;
	(void)unused;
	char bytes[1024];
	ssize_t n = read(fd, bytes, sizeof(bytes));
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return;
	if (n <= 0 || memchr(bytes, 0, n)) {
		close_event_pipe();
		return;
	}
	g_string_append_len(event_input, bytes, n);
	for (char *end; (end = strchr(event_input->str, '\n'));) {
		*end = 0;
		if (g_str_has_prefix(event_input->str, "event\tkeyboard.layout\t") ||
		    !strcmp(event_input->str, "event\tconfig.reload"))
			want_read = true;
		g_string_erase(event_input, 0, end - event_input->str + 1);
	}
	if (event_input->len > MAX_EVENT)
		close_event_pipe();
	read_layout();
}

static void subscribe(void)
{
	char *argv[] = {"tam-pane", "msg", "subscribe", "keyboard.layout", "config.reload", NULL};
	GSpawnFlags flags = G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD |
		G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_CLOEXEC_PIPES;
	if (!g_spawn_async_with_pipes(NULL, argv, NULL, flags, NULL, NULL,
		&subscriber, NULL, &event_fd, NULL, NULL))
		return;
	if (tam_loop_add_child(atom_main_loop(), subscriber, subscriber_exited, NULL) != 0) {
		keyboard_layout_stop();
		return;
	}
	if (fcntl(event_fd, F_SETFL, O_NONBLOCK) < 0 ||
	    atom_loop_watch(atom_main_loop(), event_fd, ATOM_FD_READ, read_events, NULL) != 0) {
		close_event_pipe();
		return;
	}
	event_input = g_string_sized_new(1024);
}

void keyboard_layout_update(void)
{
	if (!bar_buttons) {
		keyboard_layout_stop();
		return;
	}
	gint64 now = g_get_monotonic_time();
	if (!briefs_started) {
		briefs_started = true;
		const char *argv[] = {"xkbcli", "list", "--load-exotic", NULL};
		tam_exec_opts_t opts = {.timeout_ms = 2500, .max_output = BRIEFS_LIMIT};
		listing = tam_exec_start(atom_main_loop(), argv, &opts, briefs_done, NULL);
	}
	if (!subscriber && now >= next_subscribe) {
		next_subscribe = now + 10 * G_USEC_PER_SEC;
		subscribe();
	}
	if (now >= next_read) {
		next_read = now + 10 * G_USEC_PER_SEC;
		want_read = true;
	}
	read_layout();
}

static void button_destroyed(atom_widget *button, void *data)
{
	GList **list = data;
	*list = g_list_remove(*list, button);
}

atom_widget *keyboard_layout_add(atom_widget *parent, bool overflow)
{
	atom_widget *button = atom_button_add(parent, "");
	GList **list = overflow ? &overflow_buttons : &bar_buttons;
	if (!button || atom_on(button, ATOM_DESTROY, button_destroyed, list) ||
	    atom_on(button, ATOM_CLICKED, cycle, NULL)) {
		atom_del(button);
		return NULL;
	}
	if (!overflow)
		atom_style(button, "flat");
	*list = g_list_prepend(*list, button);
	sync_buttons(*list, overflow);
	return button;
}

void keyboard_layout_stop(void)
{
	close_event_pipe();
	if (subscriber) {
		tam_loop_remove_child(atom_main_loop(), subscriber);
		kill(subscriber, SIGKILL);
		while (waitpid(subscriber, NULL, 0) < 0 && errno == EINTR)
			;
		g_spawn_close_pid(subscriber);
		subscriber = 0;
	}
	tam_exec_finish(reading);
	tam_exec_finish(switching);
	tam_exec_finish(listing);
	reading = switching = listing = NULL;
	set_layout(NULL);
	g_clear_pointer(&briefs, g_hash_table_unref);
	briefs_started = want_read = false;
	next_read = next_subscribe = 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "clock-private.h"
#include "clock-widget.h"

#include <inttypes.h>
#include <langinfo.h>
#include <stdlib.h>
#include <string.h>

static bool valid_day(const char *key)
{
	if (strlen(key) != 10 || key[4] != '-' || key[7] != '-')
		return false;
	for (int i = 0; i < 10; i++)
		if (i != 4 && i != 7 && !g_ascii_isdigit(key[i]))
			return false;
	return g_date_valid_dmy(atoi(key + 8), atoi(key + 5), atoi(key));
}

bool clock_event_on_day(json_object *event, const char *day)
{
	const char *start = string(event, "dateKey", "");
	const char *end = string(event, "endDateKey", start);
	return valid_day(start) && valid_day(end) &&
		strcmp(start, day) <= 0 && strcmp(day, end) <= 0;
}

int clock_week_start(json_object *entry)
{
	json_object *field = member(entry, "weekStartDay");
	if (json_object_is_type(field, json_type_int)) {
		int day = json_object_get_int(field) % 7;
		return (day + 7) % 7;
	}
	g_autofree char *name = g_ascii_strdown(string(entry, "weekStartDay", ""), -1);
	g_strstrip(name);
	for (int i = 0; i < 7; i++) {
		const char *weekday = weekdays[(i + 6) % 7];
		if (!g_ascii_strcasecmp(name, weekday) ||
		    (strlen(name) == 3 && !g_ascii_strncasecmp(name, weekday, 3)))
			return i;
	}
	char *end;
	long day = strtol(name, &end, 10);
	if (end != name)
		return (int)((day % 7 + 7) % 7);
#ifdef __GLIBC__
	const unsigned char *first = (const unsigned char *)nl_langinfo(_NL_TIME_FIRST_WEEKDAY);
	uintptr_t origin = (uintptr_t)nl_langinfo(_NL_TIME_WEEK_1STDAY);
	if (first && *first >= 1 && *first <= 7 &&
	    (origin == 19971130 || origin == 19971201))
		return (*first - 1 + (origin == 19971201)) % 7;
#endif
	return 1;
}

static char *setting_text(json_object *value)
{
	if (!value || json_object_is_type(value, json_type_null))
		return g_strdup("");
	if (json_object_is_type(value, json_type_int))
		return g_strdup_printf("%" PRId64, json_object_get_int64(value));
	if (!json_object_is_type(value, json_type_string))
		return g_strdup("");
	return g_strstrip(g_strdup(json_object_get_string(value)));
}

static bool all_digits(const char *s, size_t max)
{
	size_t n = strlen(s);
	if (!n || n > max)
		return false;
	for (; *s; s++)
		if (!g_ascii_isdigit(*s))
			return false;
	return true;
}

int clock_birth_year(json_object *value, int current_year)
{
	g_autofree char *text = setting_text(value);
	if (strlen(text) != 4 || !all_digits(text, 4))
		return 0;
	int year = atoi(text);
	return year > current_year || year < current_year - 120 ? 0 : year;
}

int clock_life_expectancy(json_object *value)
{
	g_autofree char *text = setting_text(value);
	if (!all_digits(text, 9))
		return 90;
	int years = atoi(text);
	return years <= 0 || years > 150 ? 90 : years;
}

double clock_year_progress(int year, int month, int day)
{
	if (!g_date_valid_dmy(day, month, year))
		return 0;
	GDate date;
	g_date_clear(&date, 1);
	g_date_set_dmy(&date, day, month, year);
	double total = g_date_is_leap_year(year) ? 366 : 365;
	return CLAMP((g_date_get_day_of_year(&date) - 1) / total, 0, 1);
}

double clock_life_progress(int age, int expectancy)
{
	if (age <= 0 || age > 120)
		return 0;
	if (expectancy <= 0 || expectancy > 150)
		expectancy = 90;
	return CLAMP((double)age / expectancy, 0, 1);
}

bool clock_journal_args(const char *day, bool quick, const char *argv[4])
{
	if (!day || !valid_day(day))
		return false;
	size_t i = 0;
	if (quick)
		argv[i++] = "add";
	argv[i++] = "--date";
	argv[i++] = day;
	argv[i] = NULL;
	return true;
}

bool clock_meeting_url_ok(const char *url)
{
	if (!url)
		return false;
	size_t n = strlen(url);
	size_t scheme = !g_ascii_strncasecmp(url, "https://", 8) ? 8 :
		!g_ascii_strncasecmp(url, "http://", 7) ? 7 : 0;
	if (!scheme || n > 2048 || n == scheme)
		return false;
	for (const char *p = url + scheme; *p; p++)
		if (g_ascii_isspace(*p) || strchr("<>'\"", *p) || (unsigned char)*p < 0x20 || *p == 0x7f)
			return false;
	return true;
}

bool clock_time_ok(const char *t)
{
	return t && strlen(t) == 5 && g_ascii_isdigit(t[0]) && g_ascii_isdigit(t[1]) &&
		t[2] == ':' && g_ascii_isdigit(t[3]) && g_ascii_isdigit(t[4]) &&
		atoi(t) <= 23 && atoi(t + 3) <= 59;
}

char *clock_agenda_markdown(json_object *events, const char *day, const char *account)
{
	if (!day || !valid_day(day))
		return NULL;
	g_autoptr(GDateTime) date = g_date_time_new_utc(atoi(day), atoi(day + 5), atoi(day + 8), 12, 0, 0);
	g_autofree char *title = clock_format(date, "dddd, MMMM d, yyyy");
	GString *md = g_string_new(NULL);
	g_string_append_printf(md, "### %s\n\n", title);
	bool any = false;
	for (size_t i = 0; i < event_count(events); i++) {
		json_object *ev = json_object_array_get_idx(events, i);
		if (!clock_event_on_day(ev, day) ||
		    (account && strcmp(account, string(ev, "account", ""))))
			continue;
		const char *time_text = string(ev, "timeStr", "");
		if (!*time_text)
			time_text = json_object_get_boolean(member(ev, "allDay")) ? "All Day" : "";
		const char *summary = string(ev, "summary", "");
		const char *url = string(ev, "meetingUrl", "");
		const char *location = string(ev, "location", "");
		g_string_append_printf(md, "- **%s**: %s", time_text, *summary ? summary : "Event");
		if (*url)
			g_string_append_printf(md, " ([Join](%s))", url);
		if (*location && strcmp(location, url))
			g_string_append_printf(md, " \u2014 %s", location);
		g_string_append_c(md, '\n');
		any = true;
	}
	if (!any)
		g_string_append(md, "_No events scheduled._\n");
	return g_string_free(md, false);
}

GPtrArray *clock_add_args(const char *helper, const char *day, const char *title,
	bool all_day, const char *start, const char *end, const char *location)
{
	if (!helper || !day || !valid_day(day) || !title)
		return NULL;
	g_autofree char *summary = g_strstrip(g_strdup(title));
	g_autofree char *place = g_strstrip(g_strdup(location ? location : ""));
	if (!*summary || !g_utf8_validate(summary, -1, NULL) || g_utf8_strlen(summary, -1) > 512 ||
	    !g_utf8_validate(place, -1, NULL) || g_utf8_strlen(place, -1) > 2048)
		return NULL;
	if (!all_day) {
		start = start && *start ? start : "09:00";
		end = end && *end ? end : "10:00";
		if (!clock_time_ok(start) || !clock_time_ok(end))
			return NULL;
	}
	GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(argv, g_strdup(helper));
	g_ptr_array_add(argv, g_strdup("add"));
	g_ptr_array_add(argv, g_strdup_printf("--date=%s", day));
	/* The = form keeps a title that starts with a dash from reading as an option. */
	g_ptr_array_add(argv, g_strdup_printf("--summary=%s", summary));
	if (all_day) {
		g_ptr_array_add(argv, g_strdup("--all-day"));
	} else {
		g_ptr_array_add(argv, g_strdup_printf("--start-time=%s", start));
		g_ptr_array_add(argv, g_strdup_printf("--end-time=%s", end));
	}
	if (*place)
		g_ptr_array_add(argv, g_strdup_printf("--location=%s", place));
	g_ptr_array_add(argv, NULL);
	return argv;
}

/* ---- Calendar helpers and actions. Process slots live outside the panel,
 * like the stock widget's, so a save finishes after the popup closes. */
static tam_exec_proc_t *manage, *notice, *journal;
static char *manage_title, *manage_text;

void calendar_stop(void)
{
	clock_finish_job(&manage);
	clock_finish_job(&notice);
	clock_finish_job(&journal);
	g_clear_pointer(&manage_title, g_free);
	g_clear_pointer(&manage_text, g_free);
}

static char *clip(const char *text, long chars)
{
	if (!text || !g_utf8_validate(text, -1, NULL))
		return g_strdup("");
	return g_utf8_substring(text, 0, MIN(chars, g_utf8_strlen(text, -1)));
}

static void notice_done(tam_exec_result_t *result, void *data)
{
	(void)result;
	(void)data;
	clock_finish_job(&notice);
}

static void notify(const char *title, const char *message)
{
	g_autofree char *command = clock_tam_helper("tam-notification-send");
	if (!command || notice)
		return;
	g_autofree char *head = clip(title, 200), *body = clip(message, 200);
	const char *const keys[] = { "HOME", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY",
		"DBUS_SESSION_BUS_ADDRESS", NULL };
	const char *const args[] = { command, head, body, NULL };
	notice = clock_run(keys, args, 10000, notice_done, NULL);
}

struct agenda {
	atom_widget *root, *content;
	GDateTime *today, *day, *month;
	unsigned week_start;
	bool focus_day;
	int focus_nav;
	char *account;
	int birth_year, expectancy;
	clock_save_fn save;
	void (*close)(void);
	enum { EDIT_NONE, EDIT_LIFE, EDIT_EVENT } editing;
	enum { PENDING_NONE, PENDING_LIFE, PENDING_CLEAR } pending;
	enum { PICK_NONE, PICK_MONTH, PICK_YEAR } picker;
	int year_page_start;
	bool bars_menu_open;
	bool stale, all_day;
	gint64 year_press, life_press;
	atom_widget *title, *start, *end, *location, *times, *born, *span;
	char *f_title, *f_start, *f_end, *f_location, *f_born, *f_span;
	char *message, *delete_uid;
};
static struct agenda *open_agenda;
static bool show_year_bar = true;
static bool show_life_bar = true;

static void agenda_destroy(atom_widget *widget, void *data)
{
	(void)widget;
	struct agenda *agenda = data;
	if (open_agenda == agenda)
		open_agenda = NULL;
	g_date_time_unref(agenda->today);
	g_date_time_unref(agenda->day);
	g_date_time_unref(agenda->month);
	g_free(agenda->account);
	g_free(agenda->f_title);
	g_free(agenda->f_start);
	g_free(agenda->f_end);
	g_free(agenda->f_location);
	g_free(agenda->f_born);
	g_free(agenda->f_span);
	g_free(agenda->message);
	g_free(agenda->delete_uid);
	g_free(agenda);
}

static bool render_agenda(struct agenda *agenda);
void calendar_refresh(void)
{
	if (!open_agenda)
		return;
	/* Never pull a form out from under the person typing in it. */
	if (open_agenda->editing != EDIT_NONE)
		open_agenda->stale = true;
	else
		render_agenda(open_agenda);
}

static void set_message(struct agenda *agenda, const char *text)
{
	g_free(agenda->message);
	agenda->message = g_strdup(text);
}

static void manage_done(tam_exec_result_t *result, void *data)
{
	(void)data;
	clock_finish_job(&manage);
	bool ok = result->exit_code == 0;
	if (ok) {
		notify(manage_title, manage_text);
		clock_refetch_agenda();
	} else {
		notify("Calendar", "The local calendar could not be updated.");
	}
	if (open_agenda) {
		set_message(open_agenda, ok ? NULL : "The local calendar could not be updated.");
		calendar_refresh();
	}
	g_clear_pointer(&manage_title, g_free);
	g_clear_pointer(&manage_text, g_free);
}

static bool start_manage(struct agenda *agenda, GPtrArray *tail, const char *title,
	const char *text)
{
	g_autofree char *script = clock_plugin_helper("manage-event.py");
	const char *problem = clock_offline() ? "Event editing is off while offline." :
		manage ? "Another calendar update is in progress." :
		!script ? "The calendar helper is not installed." :
		!tail ? "Check the title and the times (HH:MM)." : NULL;
	if (problem) {
		set_message(agenda, problem);
		if (manage)
			notify("Calendar Busy", "Another calendar update is in progress");
		return false;
	}
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, "/usr/bin/python3");
	g_ptr_array_add(argv, script);
	for (size_t i = 0; i < tail->len && g_ptr_array_index(tail, i); i++)
		g_ptr_array_add(argv, g_ptr_array_index(tail, i));
	g_ptr_array_add(argv, NULL);
	const char *const keys[] = { "HOME", "TZ", "LANG", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", NULL };
	manage = clock_run(keys, (const char *const *)argv->pdata, 20000, manage_done, NULL);
	g_ptr_array_unref(argv);
	if (!manage) {
		set_message(agenda, "The calendar helper could not be started.");
		return false;
	}
	g_free(manage_title);
	g_free(manage_text);
	manage_title = g_strdup(title);
	manage_text = g_strdup(text);
	set_message(agenda, NULL);
	return true;
}

static void journal_done(tam_exec_result_t *result, void *data)
{
	(void)data;
	clock_finish_job(&journal);
	if (result->exit_code != 0)
		notify("Journal", "The journal terminal could not be started.");
}

static const char *const journal_env[] = {
	"HOME", "TZ", "LANG", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
	"XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS",
	"TAMLINUX_BIN", "TAM_JOURNAL_DIR", NULL
};

static void open_journal(struct agenda *agenda, bool quick)
{
	g_autofree char *day = g_date_time_format(agenda->day, "%F");
	g_autofree char *command = clock_tam_helper("tam-launch-journal");
	const char *tail[4];
	if (clock_offline() || journal || !command || !clock_journal_args(day, quick, tail))
		return;
	const char *args[] = { command, tail[0], tail[1], tail[2], NULL };
	journal = clock_run(journal_env, args, 10000, journal_done, NULL);
	if (!journal) {
		notify("Journal", "The journal terminal could not be started.");
		return;
	}
	if (agenda->close)
		agenda->close();
}

static const char *const open_env[] = {
	"HOME", "LANG", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS",
	"XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "XDG_DATA_HOME", "XDG_DATA_DIRS",
	"XDG_CONFIG_HOME", "XDG_CONFIG_DIRS", "TAM_PANE_SOCKET", NULL
};

static void open_meeting(atom_widget *button, void *data)
{
	(void)data;
	const char *url = atom_data_get(button);
	if (!clock_meeting_url_ok(url))
		return;
	/* Previews substitute a recorder so they never start a browser. */
	const char *fixture = g_getenv("TAM_DOCK_TEST_OPEN");
	const char *command = fixture && g_path_is_absolute(fixture) ? fixture : "/usr/bin/xdg-open";
	/* Detached, because a browser started by xdg-open outlives any deadline. */
	g_auto(GStrv) env = clock_closed_environment(open_env);
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, (void *)command);
	g_ptr_array_add(argv, (void *)url);
	g_ptr_array_add(argv, NULL);
	if (tam_spawn_detached((const char *const *)argv->pdata) != 0)
		notify("Calendar", "The meeting link could not be opened.");
	g_ptr_array_unref(argv);
}

static void set_date(GDateTime **dest, GDateTime *date)
{
	g_date_time_unref(*dest);
	*dest = date;
}

static GDateTime *first_day(GDateTime *date)
{
	return g_date_time_new_utc(g_date_time_get_year(date), g_date_time_get_month(date),
		1, 12, 0, 0);
}

static void select_day(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	int offset = GPOINTER_TO_INT(atom_data_get(button));
	GDateTime *day = g_date_time_add_days(agenda->month, offset);
	if (day) {
		agenda->focus_day = true;
		set_date(&agenda->day, day);
		set_date(&agenda->month, first_day(day));
		render_agenda(agenda);
	}
}

static void step_months(struct agenda *agenda, int delta)
{
	GDateTime *day = delta ? g_date_time_add_months(agenda->month, delta) :
		g_date_time_ref(agenda->today);
	if (!day)
		return;
	agenda->focus_nav = delta < 0 ? -1 : delta > 0 ? 1 : 0;
	set_date(&agenda->day, day);
	set_date(&agenda->month, first_day(day));
	render_agenda(agenda);
}

static void move_month(atom_widget *button, void *data)
{
	step_months(data, GPOINTER_TO_INT(atom_data_get(button)));
}

static bool has_account(GPtrArray *accounts, const char *name)
{
	for (size_t i = 1; i < accounts->len; i++)
		if (!strcmp(g_ptr_array_index(accounts, i), name))
			return true;
	return false;
}

static void set_account(atom_widget *dropdown, void *data)
{
	struct agenda *agenda = data;
	GPtrArray *accounts = atom_data_get(dropdown);
	size_t index = atom_dropdown_selected_get(dropdown);
	g_free(agenda->account);
	agenda->account = index > 0 && index < accounts->len ?
		g_strdup(g_ptr_array_index(accounts, index)) : NULL;
	render_agenda(agenda);
}

static void free_accounts(atom_widget *dropdown, void *data)
{
	(void)dropdown;
	g_ptr_array_unref(data);
}

static bool account_matches(struct agenda *agenda, json_object *event)
{
	return !agenda->account || !strcmp(agenda->account, string(event, "account", ""));
}

/* ---- Settings written back through the dock: week start and the life bar. */
static bool save_values(struct agenda *agenda, json_object *values)
{
	bool saved = agenda->save && agenda->save(values);
	json_object_put(values);
	if (!saved)
		set_message(agenda, "Could not save the calendar settings.");
	return saved;
}

static void toggle_week_start(struct agenda *agenda)
{
	static const char *const names[] = { "sunday", "monday" };
	unsigned next = agenda->week_start == 1 ? 0 : 1;
	json_object *values = json_object_new_object();
	json_object_object_add(values, "weekStartDay", json_object_new_string(names[next]));
	/* Applied here as well, so the grid follows even without a layout entry. */
	save_values(agenda, values);
	agenda->week_start = next;
	render_agenda(agenda);
}

static void week_start_button(atom_widget *button, void *data)
{
	(void)button;
	toggle_week_start(data);
}

static void save_form(struct agenda *agenda)
{
	struct { atom_widget **widget; char **text; } fields[] = {
		{ &agenda->title, &agenda->f_title }, { &agenda->start, &agenda->f_start },
		{ &agenda->end, &agenda->f_end }, { &agenda->location, &agenda->f_location },
		{ &agenda->born, &agenda->f_born }, { &agenda->span, &agenda->f_span },
	};
	for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
		if (*fields[i].widget) {
			g_free(*fields[i].text);
			*fields[i].text = g_strdup(atom_entry_text_get(*fields[i].widget));
		}
		*fields[i].widget = NULL;
	}
	agenda->times = NULL;
}

static void clear_form(struct agenda *agenda)
{
	g_clear_pointer(&agenda->f_title, g_free);
	g_clear_pointer(&agenda->f_start, g_free);
	g_clear_pointer(&agenda->f_end, g_free);
	g_clear_pointer(&agenda->f_location, g_free);
	g_clear_pointer(&agenda->f_born, g_free);
	g_clear_pointer(&agenda->f_span, g_free);
	agenda->all_day = false;
}

static void end_editing(struct agenda *agenda)
{
	save_form(agenda);
	clear_form(agenda);
	agenda->editing = EDIT_NONE;
	agenda->stale = false;
	render_agenda(agenda);
}

static void cancel_editing(atom_widget *widget, void *data)
{
	(void)widget;
	end_editing(data);
}

static void edit_life(struct agenda *agenda)
{
	save_form(agenda);
	clear_form(agenda);
	agenda->f_born = agenda->birth_year > 0 ? g_strdup_printf("%d", agenda->birth_year) : g_strdup("");
	agenda->f_span = g_strdup_printf("%d", agenda->expectancy);
	agenda->editing = EDIT_LIFE;
	set_message(agenda, NULL);
	render_agenda(agenda);
}

static void edit_life_button(atom_widget *widget, void *data)
{
	(void)widget;
	edit_life(data);
}

static int current_year(struct agenda *agenda)
{
	return g_date_time_get_year(agenda->today);
}

static void commit_life(atom_widget *widget, void *data)
{
	(void)widget;
	struct agenda *agenda = data;
	if (!agenda->born || !agenda->span)
		return;
	json_object *born_text = json_object_new_string(atom_entry_text_get(agenda->born));
	json_object *span_text = json_object_new_string(atom_entry_text_get(agenda->span));
	int born = clock_birth_year(born_text, current_year(agenda));
	int span = clock_life_expectancy(span_text);
	json_object_put(born_text);
	json_object_put(span_text);
	if (born != agenda->birth_year || span != agenda->expectancy) {
		json_object *values = json_object_new_object();
		json_object_object_add(values, "birthYear", json_object_new_int(born));
		json_object_object_add(values, "lifeExpectancy", json_object_new_int(span));
		if (save_values(agenda, values)) {
			agenda->birth_year = born;
			agenda->expectancy = span;
		}
	}
	end_editing(agenda);
}

/* The expectancy stays, so a later birth year brings back the person's own span. */
static void clear_life(struct agenda *agenda)
{
	if (agenda->birth_year <= 0)
		return;
	json_object *values = json_object_new_object();
	json_object_object_add(values, "birthYear", json_object_new_int(0));
	if (save_values(agenda, values))
		agenda->birth_year = 0;
	end_editing(agenda);
}

static void clear_life_button(atom_widget *widget, void *data)
{
	(void)widget;
	clear_life(data);
}

/* Canvas presses cannot delete the canvas they arrive on; act after them. */
static void run_pending(void *unused)
{
	(void)unused;
	struct agenda *agenda = open_agenda;
	if (!agenda)
		return;
	int pending = agenda->pending;
	agenda->pending = PENDING_NONE;
	if (pending == PENDING_LIFE)
		edit_life(agenda);
	else if (pending == PENDING_CLEAR)
		clear_life(agenda);
}

struct bar_data { struct agenda *agenda; bool life; };

static void draw_progress(atom_widget *canvas, struct atom_surface *s, struct atom_rect a, void *data)
{
	struct bar_data *bar = data;
	struct agenda *agenda = bar->agenda;
	double done = bar->life ?
		clock_life_progress(current_year(agenda) - agenda->birth_year, agenda->expectancy) :
		clock_year_progress(current_year(agenda), g_date_time_get_month(agenda->today),
			g_date_time_get_day_of_month(agenda->today));
	int h = MIN(a.h, atom_widget_px(canvas, 6));
	struct atom_rect track = { a.x, a.y + (a.h - h) / 2, a.w, h };
	atom_draw_rrect(s, track, h / 2, atom_widget_color(canvas, "grid"));
	track.w = (int)(a.w * done + 0.5);
	if (track.w > 0)
		atom_draw_rrect(s, track, h / 2, atom_widget_color(canvas, "accent"));
}

static bool progress_input(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	(void)canvas;
	struct bar_data *bar = data;
	struct agenda *agenda = bar->agenda;
	if (in->type != ATOM_CANVAS_PRESS || in->button != ATOM_POINTER_LEFT)
		return false;
	gint64 now = g_get_monotonic_time(), *last = bar->life ? &agenda->life_press : &agenda->year_press;
	bool twice = now - *last < 400 * 1000;
	*last = twice ? 0 : now;
	if (twice && agenda->pending == PENDING_NONE && agenda->editing == EDIT_NONE) {
		agenda->pending = bar->life ? PENDING_CLEAR : PENDING_LIFE;
		atom_loop_defer(atom_main_loop(), run_pending, NULL);
	}
	return true;
}

static void free_bar(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static void progress_row(atom_widget *parent, struct agenda *agenda, bool life)
{
	atom_widget *row = atom_box_add(parent, ATOM_HORIZONTAL);
	if (!row)
		return;
	atom_box_spacing_set(row, 8);
	atom_widget *name = button_add(row, life ? "LIFE" : "YEAR", edit_life_button, agenda);
	atom_style(name, "flat");
	atom_tooltip_set(name, life ? "Memento Mori. Click to change or hide" :
		"Year progress. Click to add a life bar");
	struct bar_data *bar = g_new0(struct bar_data, 1);
	bar->agenda = agenda;
	bar->life = life;
	atom_widget *canvas = atom_canvas_add(row, draw_progress, bar);
	if (!canvas || atom_on(canvas, ATOM_DESTROY, free_bar, bar) != 0) {
		atom_del(canvas);
		g_free(bar);
		return;
	}
	atom_expand(canvas, 1, 0);
	atom_min_size(canvas, 120, 18);
	atom_canvas_input_set(canvas, progress_input, bar);
	if (life)
		atom_tooltip_set(canvas, "Memento Mori");
	double done = life ?
		clock_life_progress(current_year(agenda) - agenda->birth_year, agenda->expectancy) :
		clock_year_progress(current_year(agenda), g_date_time_get_month(agenda->today),
			g_date_time_get_day_of_month(agenda->today));
	g_autofree char *percent = g_strdup_printf("%d%%", (int)(done * 100 + 0.5));
	atom_label_add(row, percent);
}

static atom_widget *labeled_entry(atom_widget *parent, const char *label, const char *text,
	const char *placeholder)
{
	atom_widget *row = atom_box_add(parent, ATOM_HORIZONTAL);
	atom_box_spacing_set(row, 6);
	atom_style(atom_label_add(row, label), "muted");
	atom_widget *entry = atom_entry_add(row);
	if (!entry)
		return NULL;
	atom_expand(entry, 1, 0);
	atom_entry_text_set(entry, text ? text : "");
	atom_entry_placeholder_set(entry, placeholder);
	return entry;
}

static void life_editor(atom_widget *parent, struct agenda *agenda)
{
	atom_widget *box = atom_box_add(parent, ATOM_VERTICAL);
	if (!box)
		return;
	atom_box_spacing_set(box, 4);
	atom_style(box, "card");
	atom_scope_key(box, 0, ATOM_KEY_ESC, cancel_editing, agenda);
	atom_style(atom_label_add(box, "Life bar"), "heading");
	atom_widget *about = atom_label_add(box,
		"Shows how much of a lifetime has passed: your age out of the age you set.");
	atom_label_wrap_set(about, true);
	atom_style(about, "muted");
	agenda->born = labeled_entry(box, "Born", agenda->f_born, "Birth year, such as 1980");
	agenda->span = labeled_entry(box, "Live to", agenda->f_span, "Age, 90 by default");
	if (agenda->born)
		atom_on(agenda->born, ATOM_ACTIVATED, commit_life, agenda);
	if (agenda->span)
		atom_on(agenda->span, ATOM_ACTIVATED, commit_life, agenda);
	atom_widget *buttons = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(buttons, 4);
	atom_style(button_add(buttons, "Save", commit_life, agenda), "accent");
	if (agenda->birth_year > 0)
		button_add(buttons, "Hide life bar", clear_life_button, agenda);
	button_add(buttons, "Cancel", cancel_editing, agenda);
	atom_focus(agenda->born);
}

/* ---- Local events. */
static void open_event_form(struct agenda *agenda)
{
	if (clock_offline())
		return;
	save_form(agenda);
	if (agenda->editing != EDIT_EVENT)
		clear_form(agenda);
	agenda->editing = EDIT_EVENT;
	set_message(agenda, NULL);
	render_agenda(agenda);
}

static void add_event_button(atom_widget *widget, void *data)
{
	(void)widget;
	struct agenda *agenda = data;
	if (agenda->editing == EDIT_EVENT)
		end_editing(agenda);
	else
		open_event_form(agenda);
}

static void toggle_all_day(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	agenda->all_day = !agenda->all_day;
	atom_style(button, agenda->all_day ? "accent" : NULL);
	atom_tooltip_set(button, agenda->all_day ? "All day: on" : "All day: off");
	if (agenda->times)
		atom_visible_set(agenda->times, !agenda->all_day);
}

static void submit_event(atom_widget *widget, void *data)
{
	(void)widget;
	struct agenda *agenda = data;
	g_autofree char *day = g_date_time_format(agenda->day, "%F");
	const char *title = agenda->title ? atom_entry_text_get(agenda->title) : NULL;
	g_autoptr(GPtrArray) argv = clock_add_args("manage-event.py", day, title, agenda->all_day,
		agenda->start ? atom_entry_text_get(agenda->start) : NULL,
		agenda->end ? atom_entry_text_get(agenda->end) : NULL,
		agenda->location ? atom_entry_text_get(agenda->location) : NULL);
	if (argv)
		g_ptr_array_remove_index(argv, 0);
	g_autofree char *summary = g_strstrip(g_strdup(title ? title : ""));
	g_autofree char *text = g_strdup_printf("%s (%s)", summary, day);
	if (!start_manage(agenda, argv, "Event Added", text)) {
		render_agenda(agenda);
		return;
	}
	end_editing(agenda);
}

static void event_form(atom_widget *parent, struct agenda *agenda)
{
	atom_widget *box = atom_box_add(parent, ATOM_VERTICAL);
	if (!box)
		return;
	atom_box_spacing_set(box, 4);
	atom_scope_key(box, 0, ATOM_KEY_ESC, cancel_editing, agenda);
	g_autofree char *day = clock_format(agenda->day, "dddd, MMMM d");
	g_autofree char *heading = g_strconcat("New local event · ", day, NULL);
	atom_style(atom_label_add(box, heading), "muted");
	agenda->title = labeled_entry(box, "Title", agenda->f_title, "What is happening");
	atom_widget *all_day = button_add(box, "All day", toggle_all_day, agenda);
	atom_style(all_day, agenda->all_day ? "accent" : NULL);
	atom_tooltip_set(all_day, agenda->all_day ? "All day: on" : "All day: off");
	agenda->times = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(agenda->times, 6);
	agenda->start = labeled_entry(agenda->times, "From", agenda->f_start ? agenda->f_start : "09:00", "HH:MM");
	agenda->end = labeled_entry(agenda->times, "To", agenda->f_end ? agenda->f_end : "10:00", "HH:MM");
	atom_visible_set(agenda->times, !agenda->all_day);
	agenda->location = labeled_entry(box, "Where", agenda->f_location, "Location (optional)");
	atom_widget *entries[] = { agenda->title, agenda->start, agenda->end, agenda->location };
	for (size_t i = 0; i < G_N_ELEMENTS(entries); i++)
		if (entries[i])
			atom_on(entries[i], ATOM_ACTIVATED, submit_event, agenda);
	atom_widget *buttons = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(buttons, 4);
	atom_style(button_add(buttons, "Save event", submit_event, agenda), "accent");
	button_add(buttons, "Cancel", cancel_editing, agenda);
	atom_focus(agenda->title);
}

static void delete_answer(atom_widget *owner, bool accepted, void *data)
{
	(void)owner;
	struct agenda *agenda = data;
	g_autofree char *uid = g_steal_pointer(&agenda->delete_uid);
	if (!accepted || !uid)
		return;
	g_autofree char *option = g_strdup_printf("--uid=%s", uid);
	g_autoptr(GPtrArray) tail = g_ptr_array_new();
	g_ptr_array_add(tail, "delete");
	g_ptr_array_add(tail, option);
	g_ptr_array_add(tail, NULL);
	start_manage(agenda, tail, "Event Deleted", "Local event removed");
	render_agenda(agenda);
}

static bool uid_ok(const char *uid)
{
	if (!uid)
		return false;
	size_t n = strlen(uid);
	if (!n || n > 255)
		return false;
	for (; *uid; uid++)
		if (!g_ascii_isalnum(*uid) && !strchr("@._-", *uid))
			return false;
	return true;
}

static void delete_event(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	const char *uid = atom_data_get(button);
	if (clock_offline() || !uid_ok(uid) || agenda->delete_uid)
		return;
	agenda->delete_uid = g_strdup(uid);
	if (atom_confirm(agenda->root, "Delete event", "Remove this event from the local calendar?",
	    "Delete", delete_answer, agenda) != 0)
		g_clear_pointer(&agenda->delete_uid, g_free);
}

/* ---- Agenda copy and journal. */
static void copy_agenda(struct agenda *agenda)
{
	g_autofree char *day = g_date_time_format(agenda->day, "%F");
	g_autofree char *md = clock_agenda_markdown(clock_cached_events(), day, agenda->account);
	g_autofree char *title = clock_format(agenda->day, "dddd, MMMM d, yyyy");
	if (md && atom_clipboard_set(agenda->root, md) == 0) {
		g_autofree char *text = g_strconcat(title, " agenda copied to clipboard", NULL);
		notify("Agenda Copied", text);
		set_message(agenda, "Agenda copied as Markdown");
	} else {
		set_message(agenda, "Could not copy the agenda");
	}
	render_agenda(agenda);
}

static void copy_button(atom_widget *widget, void *data)
{
	(void)widget;
	copy_agenda(data);
}

static void quick_note(atom_widget *widget, void *data)
{
	(void)widget;
	open_journal(data, true);
}

static void full_journal(atom_widget *widget, void *data)
{
	(void)widget;
	open_journal(data, false);
}

/* ---- Stock panel keys: [ ] month, { } year, t today, w week start,
 * y copy, n or a add. They are bound outside the forms so typing is safe. */
static void key_previous(atom_widget *w, void *data) { (void)w; step_months(data, -1); }
static void key_next(atom_widget *w, void *data) { (void)w; step_months(data, 1); }
static void key_year_back(atom_widget *w, void *data) { (void)w; step_months(data, -12); }
static void key_year_on(atom_widget *w, void *data) { (void)w; step_months(data, 12); }
static void key_today(atom_widget *w, void *data) { (void)w; step_months(data, 0); }
static void key_week(atom_widget *w, void *data) { (void)w; toggle_week_start(data); }
static void key_copy(atom_widget *w, void *data) { (void)w; copy_agenda(data); }
static void key_add(atom_widget *w, void *data) { (void)w; open_event_form(data); }

static void bind_keys(atom_widget *scope, struct agenda *agenda)
{
	static const struct { unsigned mods; uint32_t key; atom_cb cb; } keys[] = {
		{ 0, ATOM_KEY_LEFTBRACE, key_previous }, { 0, ATOM_KEY_RIGHTBRACE, key_next },
		{ ATOM_MOD_SHIFT, ATOM_KEY_LEFTBRACE, key_year_back },
		{ ATOM_MOD_SHIFT, ATOM_KEY_RIGHTBRACE, key_year_on },
		{ 0, ATOM_KEY_T, key_today }, { ATOM_MOD_SHIFT, ATOM_KEY_T, key_today },
		{ 0, ATOM_KEY_W, key_week }, { ATOM_MOD_SHIFT, ATOM_KEY_W, key_week },
		{ 0, ATOM_KEY_Y, key_copy }, { ATOM_MOD_SHIFT, ATOM_KEY_Y, key_copy },
		{ 0, ATOM_KEY_N, key_add }, { ATOM_MOD_SHIFT, ATOM_KEY_N, key_add },
		{ 0, ATOM_KEY_A, key_add }, { ATOM_MOD_SHIFT, ATOM_KEY_A, key_add },
	};
	for (size_t i = 0; i < G_N_ELEMENTS(keys); i++)
		atom_scope_key(scope, keys[i].mods, keys[i].key, keys[i].cb, agenda);
}

static atom_widget *section(atom_widget *col, struct agenda *agenda, bool keys)
{
	atom_widget *box = atom_box_add(col, ATOM_VERTICAL);
	if (!box)
		return NULL;
	atom_box_spacing_set(box, 4);
	atom_box_padding_set(box, 0);
	if (keys)
		bind_keys(box, agenda);
	return box;
}

static void calendar_grid(atom_widget *parent, struct agenda *agenda, json_object *events)
{
	int weekday = g_date_time_get_day_of_week(agenda->month) % 7;
	int lead = (weekday + 7 - (int)agenda->week_start) % 7;
	atom_widget *table = atom_table_add(parent, 8, 7);
	if (!table)
		return;
	atom_table_spacing_set(table, 2, 2);
	atom_widget *week = button_add(atom_table_cell_add(table, 0, 0, 1, 1), "W",
		week_start_button, agenda);
	atom_style(week, "flat");
	atom_tooltip_set(week, agenda->week_start == 1 ? "Start weeks on Sunday (w)" :
		"Start weeks on Monday (w)");
	for (unsigned i = 0; i < 7; i++) {
		g_autofree char *name = g_strndup(weekdays[(agenda->week_start + i + 6) % 7], 2);
		atom_table_column_expand_set(table, i + 1, 1);
		atom_label_add(atom_table_cell_add(table, i + 1, 0, 1, 1), name);
	}
	g_autofree char *selected = g_date_time_format(agenda->day, "%F");
	g_autofree char *today = g_date_time_format(agenda->today, "%F");
	for (int row = 0; row < 6; row++) {
		int thursday = (4 + 7 - (int)agenda->week_start) % 7;
		g_autoptr(GDateTime) anchor = g_date_time_add_days(agenda->month, row * 7 - lead + thursday);
		char number[4];
		g_snprintf(number, sizeof(number), "%02d", anchor ? g_date_time_get_week_of_year(anchor) : 0);
		atom_label_add(atom_table_cell_add(table, 0, row + 1, 1, 1), number);
		for (int col = 0; col < 7; col++) {
			int offset = row * 7 + col - lead;
			g_autoptr(GDateTime) date = g_date_time_add_days(agenda->month, offset);
			if (!date)
				continue;
			g_autofree char *key = g_date_time_format(date, "%F");
			bool marked = false;
			for (size_t i = 0; i < event_count(events) && !marked; i++)
				marked = clock_event_on_day(json_object_array_get_idx(events, i), key);
			g_autofree char *text = g_strdup_printf("%d%s", g_date_time_get_day_of_month(date),
				marked ? "·" : "");
			atom_widget *day = button_add(atom_table_cell_add(table, col + 1, row + 1, 1, 1),
				text, select_day, agenda);
			if (!day)
				continue;
			atom_expand(day, 1, 0);
			atom_data_set(day, GINT_TO_POINTER(offset));
			atom_style(day, !strcmp(key, selected) ? "accent" :
				!strcmp(key, today) ? "default" : "flat");
			if (!strcmp(key, selected) && agenda->focus_day)
				atom_focus(day);
		}
	}
}

/* manage-event.py deletes from local.ics only, so other files keep their events. */
static bool from_local_ics(json_object *event)
{
	const char *path = string(event, "localPath", "");
	const char *local_ics = clock_local_ics();
	if (!local_ics || !g_path_is_absolute(path))
		return false;
	g_autofree char *a = g_canonicalize_filename(path, NULL);
	g_autofree char *b = g_canonicalize_filename(local_ics, NULL);
	return !strcmp(a, b);
}

static void free_text(atom_widget *widget, void *data)
{
	(void)data;
	g_free(atom_data_get(widget));
}

static void event_row(atom_widget *parent, struct agenda *agenda, json_object *event)
{
	const char *time_text = string(event, "timeStr",
		json_object_get_boolean(member(event, "allDay")) ? "All Day" : "");
	const char *summary = string(event, "summary", "Event");
	const char *account = string(event, "account", "");
	const char *location = string(event, "location", "");
	const char *url = string(event, "meetingUrl", "");
	const char *uid = string(event, "id", "");
	g_autofree char *line = g_strconcat(time_text, *time_text ? "  " : "",
		*summary ? summary : "Event", *account ? " · " : "", account,
		*location ? "\n" : "", location, NULL);
	atom_label_wrap_set(atom_label_add(parent, line), true);
	bool join = clock_meeting_url_ok(url);
	bool removable = !clock_offline() && json_object_get_boolean(member(event, "isLocal")) &&
		uid_ok(uid) && from_local_ics(event);
	if (!join && !removable)
		return;
	atom_widget *actions = atom_box_add(parent, ATOM_HORIZONTAL);
	atom_box_spacing_set(actions, 4);
	/* Own copies: a cache reload during a form replaces the strings. */
	if (join) {
		atom_widget *open = button_add(actions, "Join", open_meeting, agenda);
		if (open && atom_on(open, ATOM_DESTROY, free_text, NULL) == 0) {
			atom_data_set(open, g_strdup(url));
			atom_tooltip_set(open, url);
		} else {
			atom_del(open);
		}
	}
	if (removable) {
		atom_widget *remove = button_add(actions, "Delete", delete_event, agenda);
		if (remove && atom_on(remove, ATOM_DESTROY, free_text, NULL) == 0) {
			atom_data_set(remove, g_strdup(uid));
			atom_tooltip_set(remove, "Delete local event");
		} else {
			atom_del(remove);
		}
	}
}

static bool is_same_day(GDateTime *a, GDateTime *b)
{
	return a && b &&
		g_date_time_get_year(a) == g_date_time_get_year(b) &&
		g_date_time_get_month(a) == g_date_time_get_month(b) &&
		g_date_time_get_day_of_month(a) == g_date_time_get_day_of_month(b);
}

static void toggle_month_picker(atom_widget *button, void *data)
{
	(void)button;
	struct agenda *agenda = data;
	agenda->picker = agenda->picker == PICK_MONTH ? PICK_NONE : PICK_MONTH;
	render_agenda(agenda);
}

static void toggle_year_picker(atom_widget *button, void *data)
{
	(void)button;
	struct agenda *agenda = data;
	if (agenda->picker == PICK_YEAR) {
		agenda->picker = PICK_NONE;
	} else {
		agenda->picker = PICK_YEAR;
		agenda->year_page_start = g_date_time_get_year(agenda->month) - 5;
	}
	render_agenda(agenda);
}

static void pick_month_cb(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	int m = GPOINTER_TO_INT(atom_data_get(button));
	if (m < 1 || m > 12)
		return;
	int y = g_date_time_get_year(agenda->month);
	g_date_time_unref(agenda->month);
	agenda->month = g_date_time_new_utc(y, m, 1, 12, 0, 0);
	agenda->picker = PICK_NONE;
	render_agenda(agenda);
}

static void pick_year_cb(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	int y = GPOINTER_TO_INT(atom_data_get(button));
	int m = g_date_time_get_month(agenda->month);
	g_date_time_unref(agenda->month);
	agenda->month = g_date_time_new_utc(y, m, 1, 12, 0, 0);
	agenda->picker = PICK_NONE;
	render_agenda(agenda);
}

static void carousel_years_cb(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	int delta = GPOINTER_TO_INT(atom_data_get(button));
	agenda->year_page_start += delta;
	render_agenda(agenda);
}

static void toggle_bars_menu(atom_widget *button, void *data)
{
	(void)button;
	struct agenda *agenda = data;
	agenda->bars_menu_open = !agenda->bars_menu_open;
	render_agenda(agenda);
}

static void toggle_year_bar_cb(atom_widget *button, void *data)
{
	(void)button;
	struct agenda *agenda = data;
	show_year_bar = !show_year_bar;
	render_agenda(agenda);
}

static void toggle_life_bar_cb(atom_widget *button, void *data)
{
	(void)button;
	struct agenda *agenda = data;
	if (show_life_bar && agenda->birth_year > 0) {
		show_life_bar = false;
	} else {
		show_life_bar = true;
		if (agenda->birth_year <= 0)
			agenda->editing = EDIT_LIFE;
	}
	render_agenda(agenda);
}

static void go_today_cb(atom_widget *button, void *data)
{
	struct agenda *agenda = data;
	agenda->picker = PICK_NONE;
	move_month(button, agenda);
}

static void render_month_picker(atom_widget *parent, struct agenda *agenda)
{
	static const char *const short_months[12] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	int cur_m = g_date_time_get_month(agenda->month);
	atom_widget *grid = atom_table_add(parent, 4, 3);
	if (!grid)
		return;
	atom_table_spacing_set(grid, 4, 4);
	for (size_t c = 0; c < 4; c++)
		atom_table_column_expand_set(grid, c, 1);
	for (int i = 0; i < 12; i++) {
		atom_widget *cell = atom_table_cell_add(grid, (size_t)(i % 4), (size_t)(i / 4), 1, 1);
		atom_widget *b = button_add(cell, short_months[i], pick_month_cb, agenda);
		if (b) {
			atom_data_set(b, GINT_TO_POINTER(i + 1));
			atom_expand(b, 1, 0);
			if (i + 1 == cur_m)
				atom_style(b, "accent");
		}
	}
}

static void render_year_picker(atom_widget *parent, struct agenda *agenda)
{
	int cur_y = g_date_time_get_year(agenda->month);
	int start = agenda->year_page_start;
	atom_widget *hdr = atom_box_add(parent, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 4);
	atom_widget *prev = button_add(hdr, "‹", carousel_years_cb, agenda);
	if (prev)
		atom_data_set(prev, GINT_TO_POINTER(-12));
	g_autofree char *range = g_strdup_printf("%d – %d", start, start + 11);
	atom_widget *rl = atom_label_add(hdr, range);
	atom_expand(rl, 1, 0);
	atom_align(rl, ATOM_CENTER, ATOM_CENTER);
	atom_style(rl, "small");
	atom_widget *next = button_add(hdr, "›", carousel_years_cb, agenda);
	if (next)
		atom_data_set(next, GINT_TO_POINTER(12));

	atom_widget *grid = atom_table_add(parent, 4, 3);
	if (!grid)
		return;
	atom_table_spacing_set(grid, 4, 4);
	for (size_t c = 0; c < 4; c++)
		atom_table_column_expand_set(grid, c, 1);
	for (int i = 0; i < 12; i++) {
		int y = start + i;
		g_autofree char *yl = g_strdup_printf("%d", y);
		atom_widget *cell = atom_table_cell_add(grid, (size_t)(i % 4), (size_t)(i / 4), 1, 1);
		atom_widget *b = button_add(cell, yl, pick_year_cb, agenda);
		if (b) {
			atom_data_set(b, GINT_TO_POINTER(y));
			atom_expand(b, 1, 0);
			if (y == cur_y)
				atom_style(b, "accent");
		}
	}
}

static bool render_agenda(struct agenda *agenda)
{
	save_form(agenda);
	atom_del(agenda->content);
	/* The month stays put; only the day below it scrolls. */
	atom_widget *body = atom_box_add(agenda->root, ATOM_VERTICAL);
	agenda->content = body;
	if (!body)
		return false;
	atom_expand(body, 1, 1);
	atom_box_spacing_set(body, 4);
	atom_box_padding_set(body, 0);
	bool editing = agenda->editing != EDIT_NONE;

	/* Focus rings draw up to 3 pixels outside a widget; keep them in view. */
	atom_widget *fixed = section(body, agenda, false);
	atom_box_padding_set(fixed, 3);
	atom_widget *top = section(fixed, agenda, true);
	g_autofree char *today_str = clock_format(agenda->today, "dddd, MMMM d, yyyy");
	g_autofree char *today_banner = g_strdup_printf("Today is %s", today_str);
	atom_widget *today_btn = button_add(top, today_banner, go_today_cb, agenda);
	if (today_btn) {
		atom_style(today_btn, "flat");
		atom_expand(today_btn, 1, 0);
		atom_tooltip_set(today_btn, "Return to today (t)");
	}

	if (show_year_bar)
		progress_row(top, agenda, false);
	if (show_life_bar && agenda->birth_year > 0)
		progress_row(top, agenda, true);

	/* The life editor is modal: it sits under the bars and the month and
	 * day wait until it is saved or cancelled. */
	if (agenda->editing == EDIT_LIFE) {
		life_editor(section(fixed, agenda, false), agenda);
		return true;
	}

	atom_widget *scroll = atom_scroller_add(body);
	atom_widget *col = scroll ? atom_box_add(scroll, ATOM_VERTICAL) : NULL;
	if (!col)
		return false;
	atom_expand(scroll, 1, 1);
	atom_scroller_policy_set(scroll, ATOM_SCROLL_OFF, ATOM_SCROLL_AUTO);
	atom_scroller_keyboard_set(scroll, true);
	atom_box_spacing_set(col, 4);
	atom_box_padding_set(col, 3);
	atom_widget *mid = section(fixed, agenda, true);

	json_object *events = clock_cached_events();
	calendar_grid(mid, agenda, events);
	agenda->focus_day = false;

	atom_widget *nav = atom_box_add(mid, ATOM_HORIZONTAL);
	atom_box_spacing_set(nav, 4);
	atom_widget *previous = button_add(nav, "‹", move_month, agenda);
	atom_data_set(previous, GINT_TO_POINTER(-1));
	atom_widget *nav_l = atom_label_add(nav, "");
	atom_expand(nav_l, 1, 0);
	g_autofree char *m_name = clock_format(agenda->month, "MMMM");
	atom_widget *m_btn = button_add(nav, m_name, toggle_month_picker, agenda);
	if (m_btn) {
		atom_style(m_btn, agenda->picker == PICK_MONTH ? "accent" : "flat");
		atom_tooltip_set(m_btn, "Choose month");
	}
	g_autofree char *y_name = g_strdup_printf("%d", g_date_time_get_year(agenda->month));
	atom_widget *y_btn = button_add(nav, y_name, toggle_year_picker, agenda);
	if (y_btn) {
		atom_style(y_btn, agenda->picker == PICK_YEAR ? "accent" : "flat");
		atom_tooltip_set(y_btn, "Choose year");
	}
	atom_widget *nav_r = atom_label_add(nav, "");
	atom_expand(nav_r, 1, 0);
	atom_widget *next = button_add(nav, "›", move_month, agenda);
	atom_data_set(next, GINT_TO_POINTER(1));
	if (!agenda->focus_day && !editing)
		atom_focus(agenda->focus_nav < 0 ? previous : agenda->focus_nav > 0 ? next : today_btn);

	if (agenda->picker == PICK_MONTH)
		render_month_picker(mid, agenda);
	else if (agenda->picker == PICK_YEAR)
		render_year_picker(mid, agenda);

	atom_separator_add(mid);
	g_autofree char *date_base = clock_format(agenda->day, "dddd, MMMM d");
	g_autofree char *date = is_same_day(agenda->day, agenda->today)
		? g_strdup_printf("%s (Today)", date_base)
		: g_strdup(date_base);
	atom_style(atom_label_add(mid, date), "heading");
	atom_widget *actions = atom_box_add(mid, ATOM_HORIZONTAL);
	atom_box_spacing_set(actions, 4);
	if (!clock_offline()) {
		atom_widget *add = button_add(actions, "Add event", add_event_button, agenda);
		atom_tooltip_set(add, "Add local event (n)");
		if (agenda->editing == EDIT_EVENT)
			atom_style(add, "accent");
	}
	atom_tooltip_set(button_add(actions, "Copy", copy_button, agenda),
		"Copy agenda as Markdown (y)");
	if (!clock_offline()) {
		atom_tooltip_set(button_add(actions, "Note", quick_note, agenda),
			"Quick note for this date");
		atom_tooltip_set(button_add(actions, "Journal", full_journal, agenda),
			"Open journal for this date");
	}
	atom_widget *bars_btn = button_add(actions, "Bars", toggle_bars_menu, agenda);
	if (bars_btn) {
		if (agenda->bars_menu_open)
			atom_style(bars_btn, "accent");
		atom_tooltip_set(bars_btn, "Show or hide Year and Life bars");
	}
	if (agenda->bars_menu_open) {
		atom_widget *brow = atom_box_add(mid, ATOM_HORIZONTAL);
		atom_box_padding_set(brow, 0);
		atom_box_spacing_set(brow, 6);
		atom_widget *yb = button_add(brow,
			show_year_bar ? "Year bar: On" : "Year bar: Off",
			toggle_year_bar_cb, agenda);
		if (yb) {
			atom_expand(yb, 1, 0);
			atom_style(yb, show_year_bar ? "accent" : "flat");
		}
		bool life_shown = show_life_bar && agenda->birth_year > 0;
		atom_widget *lb = button_add(brow,
			life_shown ? "Life bar: On" : "Life bar: Off",
			toggle_life_bar_cb, agenda);
		if (lb) {
			atom_expand(lb, 1, 0);
			atom_style(lb, life_shown ? "accent" : "flat");
		}
	}
	if (agenda->message)
		atom_style(atom_label_add(mid, agenda->message), "muted");
	else if (manage)
		atom_style(atom_label_add(mid, "Updating the local calendar…"), "muted");
	if (agenda->editing == EDIT_EVENT)
		event_form(section(col, agenda, false), agenda);

	atom_widget *bottom = section(col, agenda, true);
	GPtrArray *accounts = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(accounts, g_strdup("All calendars"));
	size_t selected = 0;
	for (size_t i = 0; i < event_count(events); i++) {
		const char *account = string(json_object_array_get_idx(events, i), "account", "");
		if (*account && !has_account(accounts, account)) {
			if (!g_strcmp0(account, agenda->account))
				selected = accounts->len;
			g_ptr_array_add(accounts, g_strdup(account));
		}
	}
	if (!selected)
		g_clear_pointer(&agenda->account, g_free);
	if (accounts->len > 1) {
		atom_widget *picker = atom_dropdown_add(bottom, (const char *const *)accounts->pdata, accounts->len);
		if (picker && atom_on(picker, ATOM_DESTROY, free_accounts, accounts) == 0) {
			atom_data_set(picker, accounts);
			atom_on(picker, ATOM_SELECTED, set_account, agenda);
			atom_dropdown_selected_set(picker, selected);
			accounts = NULL;
		}
	}
	if (accounts)
		g_ptr_array_unref(accounts);

	g_autofree char *key = g_date_time_format(agenda->day, "%F");
	bool any = false;
	for (size_t i = 0; i < event_count(events); i++) {
		json_object *event = json_object_array_get_idx(events, i);
		if (!clock_event_on_day(event, key) || !account_matches(agenda, event))
			continue;
		event_row(bottom, agenda, event);
		any = true;
	}
	if (!any)
		atom_style(atom_label_add(bottom, "No events scheduled"), "muted");
	return previous && next && today_btn;
}

bool clock_agenda(atom_widget *parent, json_object *entry, clock_save_fn save,
	void (*close)(void))
{
	struct agenda *agenda = g_new0(struct agenda, 1);
	g_autoptr(GDateTime) local = g_date_time_new_now_local();
	agenda->today = g_date_time_new_utc(g_date_time_get_year(local),
		g_date_time_get_month(local), g_date_time_get_day_of_month(local), 12, 0, 0);
	agenda->day = g_date_time_ref(agenda->today);
	agenda->month = first_day(agenda->today);
	agenda->week_start = clock_week_start(entry);
	agenda->birth_year = clock_birth_year(member(entry, "birthYear"), current_year(agenda));
	agenda->expectancy = clock_life_expectancy(member(entry, "lifeExpectancy"));
	agenda->save = save;
	agenda->close = close;
	agenda->root = parent;
	if (atom_on(parent, ATOM_DESTROY, agenda_destroy, agenda) != 0) {
		agenda_destroy(NULL, agenda);
		return false;
	}
	open_agenda = agenda;
	clock_refresh_on_open();
	return render_agenda(agenda);
}

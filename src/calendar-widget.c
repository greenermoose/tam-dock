/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "clock-private.h"
#include "clock-widget.h"

#include <inttypes.h>
#include <langinfo.h>
#include <math.h>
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
	enum { EDIT_NONE, EDIT_LIFE, EDIT_EVENT, EDIT_SETTINGS } editing;
	enum {
		PENDING_NONE, PENDING_LIFE, PENDING_CLEAR, PENDING_DAY,
		PENDING_SETTINGS, PENDING_TODAY, PENDING_CLOSE,
		PENDING_TOGGLE_YEAR, PENDING_TOGGLE_LIFE, PENDING_TOGGLE_WEEKS
	} pending;
	int pending_day_offset;
	enum { PICK_NONE, PICK_MONTH, PICK_YEAR } picker;
	int year_page_start;
	bool show_year_bar, show_life_bar, show_week_numbers;
	bool stale, all_day;
	gint64 year_press, life_press;
	atom_widget *title, *start, *end, *location, *times, *born, *span;
	char *f_title, *f_start, *f_end, *f_location, *f_born, *f_span;
	char *message, *delete_uid;
};
static struct agenda *open_agenda;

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

static void select_day_offset(struct agenda *agenda, int offset)
{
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

static void set_week_start(struct agenda *agenda, unsigned next)
{
	static const char *const names[] = { "sunday", "monday" };
	next = next ? 1 : 0;
	if (agenda->week_start == next)
		return;
	json_object *values = json_object_new_object();
	json_object_object_add(values, "weekStartDay", json_object_new_string(names[next]));
	/* Applied here as well, so the grid follows even without a layout entry. */
	save_values(agenda, values);
	agenda->week_start = next;
	render_agenda(agenda);
}

static void toggle_week_start(struct agenda *agenda)
{
	set_week_start(agenda, agenda->week_start == 1 ? 0 : 1);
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

static void toggle_settings(struct agenda *agenda);
static void go_today(struct agenda *agenda);
static void toggle_year_bar(struct agenda *agenda);
static void toggle_life_bar(struct agenda *agenda);
static void toggle_week_numbers(struct agenda *agenda);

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
	else if (pending == PENDING_DAY)
		select_day_offset(agenda, agenda->pending_day_offset);
	else if (pending == PENDING_SETTINGS)
		toggle_settings(agenda);
	else if (pending == PENDING_TODAY)
		go_today(agenda);
	else if (pending == PENDING_CLOSE && agenda->close)
		agenda->close();
	else if (pending == PENDING_TOGGLE_YEAR)
		toggle_year_bar(agenda);
	else if (pending == PENDING_TOGGLE_LIFE)
		toggle_life_bar(agenda);
	else if (pending == PENDING_TOGGLE_WEEKS)
		toggle_week_numbers(agenda);
}

static atom_color cal_with_alpha(atom_color c, uint8_t a)
{
	return ((atom_color)a << 24) | (c & 0x00ffffffu);
}

struct bar_data { struct agenda *agenda; bool life; bool active; };

static void draw_progress(atom_widget *canvas, struct atom_surface *s, struct atom_rect a, void *data)
{
	struct bar_data *bar = data;
	struct agenda *agenda = bar->agenda;
	double done = bar->life ?
		(agenda->birth_year > 0
			? clock_life_progress(current_year(agenda) - agenda->birth_year, agenda->expectancy)
			: 0.0) :
		clock_year_progress(current_year(agenda), g_date_time_get_month(agenda->today),
			g_date_time_get_day_of_month(agenda->today));
	int h = MIN(a.h, atom_widget_px(canvas, 6));
	struct atom_rect track = { a.x, a.y + (a.h - h) / 2, a.w, h };
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color track_col = bar->active ? atom_widget_color(canvas, "grid") : cal_with_alpha(fg, 24);
	atom_color fill_col = bar->active ? atom_widget_color(canvas, "accent") : cal_with_alpha(fg, 72);
	atom_draw_rrect(s, track, h / 2, track_col);
	track.w = (int)(a.w * done + 0.5);
	if (track.w > 0)
		atom_draw_rrect(s, track, h / 2, fill_col);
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

static void progress_row(atom_widget *parent, struct agenda *agenda, bool life, bool active)
{
	atom_widget *row = atom_box_add(parent, ATOM_HORIZONTAL);
	if (!row)
		return;
	atom_box_spacing_set(row, 8);
	atom_widget *name = button_add(row, life ? "LIFE" : "YEAR", edit_life_button, agenda);
	atom_style(name, active ? "flat" : "muted");
	atom_tooltip_set(name, life ? "Memento Mori. Click to change or hide" :
		"Year progress. Click to add a life bar");
	struct bar_data *bar = g_new0(struct bar_data, 1);
	bar->agenda = agenda;
	bar->life = life;
	bar->active = active;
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
		(agenda->birth_year > 0
			? clock_life_progress(current_year(agenda) - agenda->birth_year, agenda->expectancy)
			: 0.0) :
		clock_year_progress(current_year(agenda), g_date_time_get_month(agenda->today),
			g_date_time_get_day_of_month(agenda->today));
	g_autofree char *percent = (life && agenda->birth_year <= 0)
		? g_strdup("—")
		: g_strdup_printf("%d%%", (int)(done * 100 + 0.5));
	atom_widget *pl = atom_label_add(row, percent);
	if (pl && !active)
		atom_style(pl, "muted");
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

struct cal_cell {
	int day_num;
	int offset;
	bool in_month;
	bool is_today;
	bool is_selected;
	atom_color dots[4];
	int dot_count;
};

struct cal_grid {
	struct agenda *agenda;
	bool show_weeks;
	int hover_row;
	int hover_col;
	int week_nums[6];
	char headers[7][4];
	struct cal_cell cells[6][7];
	struct atom_rect last_area;
};

static void cal_grid_metrics(const struct cal_grid *g, const atom_widget *canvas,
	struct atom_rect area, int *hdr_h, int *w_area, double *day_w, double *row_h)
{
	*hdr_h = atom_widget_px(canvas, 22);
	if (*hdr_h < 16)
		*hdr_h = 16;
	if (g->show_weeks) {
		*w_area = (int)lround(area.w * 0.13);
		int min_w = atom_widget_px(canvas, 32);
		if (*w_area < min_w)
			*w_area = min_w;
	} else {
		*w_area = 0;
	}
	*day_w = (double)(area.w - *w_area) / 7.0;
	*row_h = (double)(area.h - *hdr_h) / 6.0;
}

static void draw_cal_grid(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct cal_grid *g = data;
	g->last_area = area;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_draw_fill(s, area, bg);

	int hdr_h = 0, w_area = 0;
	double day_w = 0, row_h = 0;
	cal_grid_metrics(g, canvas, area, &hdr_h, &w_area, &day_w, &row_h);
	if (day_w < 8 || row_h < 8)
		return;

	struct atom_font *f_hdr = atom_widget_font(canvas, ATOM_FONT_SANS, 10);
	struct atom_font *f_num = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *f_wk = atom_widget_font(canvas, ATOM_FONT_SANS, 10);

	atom_color hdr_col = cal_with_alpha(fg, 130);
	atom_color wk_col = cal_with_alpha(fg, 110);
	atom_color in_month_col = cal_with_alpha(fg, 245);
	atom_color out_month_col = cal_with_alpha(fg, 95);
	atom_color div_col = cal_with_alpha(fg, 48);

	int pad_div = atom_widget_px(canvas, 4);
	int w_col_w = g->show_weeks ? (w_area - pad_div) : 0;

	/* Header row: W and SUN..SAT */
	if (f_hdr) {
		int ty = area.y + (hdr_h - f_hdr->line_h) / 2 + f_hdr->ascent;
		if (g->show_weeks) {
			int tw = atom_text_width(f_hdr, "W", 1);
			int tx = area.x + (w_col_w - tw) / 2;
			atom_text_draw_fit(s, f_hdr, tx, ty, "W", 1, w_col_w, hdr_col);
		}
		for (int c = 0; c < 7; c++) {
			int cx = area.x + w_area + (int)lround(c * day_w);
			int cw = (int)lround((c + 1) * day_w) - (int)lround(c * day_w);
			size_t len = strlen(g->headers[c]);
			int tw = atom_text_width(f_hdr, g->headers[c], len);
			int tx = cx + (cw - tw) / 2;
			atom_text_draw_fit(s, f_hdr, tx, ty, g->headers[c], len, cw, hdr_col);
		}
	}

	/* Vertical divider line between week numbers and days */
	if (g->show_weeks) {
		int line_w = atom_widget_px(canvas, 1);
		if (line_w < 1)
			line_w = 1;
		int div_x = area.x + w_area - pad_div / 2 - line_w / 2;
		int top_pad = atom_widget_px(canvas, 4);
		int bot_pad = atom_widget_px(canvas, 4);
		struct atom_rect div_r = {
			div_x,
			area.y + hdr_h + top_pad,
			line_w,
			area.h - hdr_h - top_pad - bot_pad
		};
		if (div_r.h > 0)
			atom_draw_fill(s, div_r, div_col);
	}

	int inset = atom_widget_px(canvas, 2);
	int rad = atom_widget_px(canvas, 5);
	int bw = atom_widget_px(canvas, 1);
	if (bw < 1)
		bw = 1;
	float dot_r = (float)atom_widget_px(canvas, 2) + 0.5f;
	float dot_step = (float)atom_widget_px(canvas, 7);

	for (int r = 0; r < 6; r++) {
		int ry = area.y + hdr_h + (int)lround(r * row_h);
		int rh = (int)lround((r + 1) * row_h) - (int)lround(r * row_h);

		if (g->show_weeks && f_wk) {
			char wbuf[8];
			g_snprintf(wbuf, sizeof(wbuf), "%d", g->week_nums[r]);
			size_t wlen = strlen(wbuf);
			int tw = atom_text_width(f_wk, wbuf, wlen);
			int tx = area.x + (w_col_w - tw) / 2;
			int ty = ry + (rh - f_wk->line_h) / 2 + f_wk->ascent - atom_widget_px(canvas, 3);
			atom_text_draw_fit(s, f_wk, tx, ty, wbuf, wlen, w_col_w, wk_col);
		}

		for (int c = 0; c < 7; c++) {
			const struct cal_cell *cell = &g->cells[r][c];
			int cx = area.x + w_area + (int)lround(c * day_w);
			int cw = (int)lround((c + 1) * day_w) - (int)lround(c * day_w);
			struct atom_rect cr = {
				cx + inset,
				ry + inset,
				cw - 2 * inset,
				rh - 2 * inset
			};
			bool hovered = (r == g->hover_row && c == g->hover_col);

			if (cell->is_selected) {
				atom_draw_rrect(s, cr, rad, cal_with_alpha(accent, 48));
				atom_draw_rrect_border(s, cr, rad, bw, cal_with_alpha(accent, 190));
			} else if (cell->is_today) {
				if (hovered)
					atom_draw_rrect(s, cr, rad, cal_with_alpha(fg, 22));
				atom_draw_rrect_border(s, cr, rad, bw, cal_with_alpha(accent, 140));
			} else if (hovered) {
				atom_draw_rrect(s, cr, rad, cal_with_alpha(fg, 22));
			}

			/* Day number */
			if (f_num) {
				char dbuf[8];
				g_snprintf(dbuf, sizeof(dbuf), "%d", cell->day_num);
				size_t dlen = strlen(dbuf);
				int tw = atom_text_width(f_num, dbuf, dlen);
				int tx = cx + (cw - tw) / 2;
				int num_area_h = rh - atom_widget_px(canvas, 10);
				int ty = ry + (num_area_h - f_num->line_h) / 2 + f_num->ascent + atom_widget_px(canvas, 1);
				atom_color tc = (cell->is_today || cell->is_selected)
					? accent
					: (cell->in_month ? in_month_col : out_month_col);
				atom_text_draw_fit(s, f_num, tx, ty, dbuf, dlen, cw, tc);
			}

			/* Colored event dots under the day number */
			if (cell->dot_count > 0) {
				float total_w = (cell->dot_count - 1) * dot_step;
				float start_x = cx + cw * 0.5f - total_w * 0.5f;
				float dot_y = (float)(ry + rh - atom_widget_px(canvas, 7));
				for (int d = 0; d < cell->dot_count; d++) {
					atom_draw_disc(s, start_x + d * dot_step, dot_y, dot_r, cell->dots[d]);
				}
			}
		}
	}
}

static bool cal_grid_hit(const struct cal_grid *g, const atom_widget *canvas,
	int x, int y, int *out_row, int *out_col)
{
	int hdr_h = 0, w_area = 0;
	double day_w = 0, row_h = 0;
	cal_grid_metrics(g, canvas, g->last_area, &hdr_h, &w_area, &day_w, &row_h);
	if (day_w <= 0 || row_h <= 0 || y < hdr_h || x < w_area)
		return false;
	int r = (int)((y - hdr_h) / row_h);
	int c = (int)((x - w_area) / day_w);
	if (r < 0 || r >= 6 || c < 0 || c >= 7)
		return false;
	*out_row = r;
	*out_col = c;
	return true;
}

static bool input_cal_grid(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	struct cal_grid *g = data;
	struct agenda *agenda = g->agenda;
	if (!agenda)
		return false;

	if (in->type == ATOM_CANVAS_MOTION) {
		int r = -1, c = -1;
		bool hit = cal_grid_hit(g, canvas, in->x, in->y, &r, &c);
		atom_canvas_cursor_set(canvas, hit ? ATOM_CANVAS_CURSOR_POINTER : ATOM_CANVAS_CURSOR_DEFAULT);
		if (r != g->hover_row || c != g->hover_col) {
			g->hover_row = r;
			g->hover_col = c;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_LEAVE) {
		if (g->hover_row != -1 || g->hover_col != -1) {
			g->hover_row = -1;
			g->hover_col = -1;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_PRESS && in->button == ATOM_POINTER_LEFT) {
		int r = -1, c = -1;
		if (cal_grid_hit(g, canvas, in->x, in->y, &r, &c) && agenda->pending == PENDING_NONE) {
			agenda->pending_day_offset = g->cells[r][c].offset;
			agenda->pending = PENDING_DAY;
			atom_loop_defer(atom_main_loop(), run_pending, NULL);
			return true;
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_KEY && agenda->pending == PENDING_NONE) {
		if (in->key == ATOM_KEY_ENTER) {
			agenda->pending = PENDING_TODAY;
			atom_loop_defer(atom_main_loop(), run_pending, NULL);
			return true;
		}
		int delta = 0;
		if (in->key == ATOM_KEY_LEFT)
			delta = -1;
		else if (in->key == ATOM_KEY_RIGHT)
			delta = 1;
		else if (in->key == ATOM_KEY_UP)
			delta = -7;
		else if (in->key == ATOM_KEY_DOWN)
			delta = 7;
		if (delta != 0) {
			GTimeSpan diff = g_date_time_difference(agenda->day, agenda->month);
			int cur_off = (int)(diff / G_TIME_SPAN_DAY);
			agenda->pending_day_offset = cur_off + delta;
			agenda->pending = PENDING_DAY;
			atom_loop_defer(atom_main_loop(), run_pending, NULL);
			return true;
		}
	}
	return false;
}

static void free_cal_grid(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static atom_widget *calendar_grid(atom_widget *parent, struct agenda *agenda, json_object *events)
{
	struct cal_grid *g = g_new0(struct cal_grid, 1);
	g->agenda = agenda;
	g->show_weeks = agenda->show_week_numbers;
	g->hover_row = -1;
	g->hover_col = -1;

	for (unsigned i = 0; i < 7; i++) {
		const char *wd = weekdays[(agenda->week_start + i + 6) % 7];
		for (int k = 0; k < 3 && wd[k]; k++)
			g->headers[i][k] = g_ascii_toupper(wd[k]);
		g->headers[i][3] = '\0';
	}

	int weekday = g_date_time_get_day_of_week(agenda->month) % 7;
	int lead = (weekday + 7 - (int)agenda->week_start) % 7;
	int cur_month = g_date_time_get_month(agenda->month);
	int cur_year = g_date_time_get_year(agenda->month);
	g_autofree char *selected = g_date_time_format(agenda->day, "%F");
	g_autofree char *today = g_date_time_format(agenda->today, "%F");
	size_t n_ev = event_count(events);

	for (int row = 0; row < 6; row++) {
		int thursday = (4 + 7 - (int)agenda->week_start) % 7;
		g_autoptr(GDateTime) anchor = g_date_time_add_days(agenda->month, row * 7 - lead + thursday);
		g->week_nums[row] = anchor ? g_date_time_get_week_of_year(anchor) : 0;

		for (int col = 0; col < 7; col++) {
			int offset = row * 7 + col - lead;
			g_autoptr(GDateTime) date = g_date_time_add_days(agenda->month, offset);
			if (!date)
				continue;
			struct cal_cell *cell = &g->cells[row][col];
			cell->day_num = g_date_time_get_day_of_month(date);
			cell->offset = offset;
			cell->in_month = g_date_time_get_month(date) == cur_month &&
				g_date_time_get_year(date) == cur_year;
			g_autofree char *key = g_date_time_format(date, "%F");
			cell->is_today = !strcmp(key, today);
			cell->is_selected = !strcmp(key, selected);

			for (size_t i = 0; i < n_ev && cell->dot_count < 4; i++) {
				json_object *ev = json_object_array_get_idx(events, i);
				if (!clock_event_on_day(ev, key) || !account_matches(agenda, ev))
					continue;
				const char *cs = string(ev, "color", "");
				atom_color dc = ATOM_RGB(0x42, 0x85, 0xf4);
				if (*cs)
					atom_color_parse(cs, &dc);
				bool dup = false;
				for (int d = 0; d < cell->dot_count; d++) {
					if (cell->dots[d] == dc) {
						dup = true;
						break;
					}
				}
				if (!dup)
					cell->dots[cell->dot_count++] = dc;
			}
		}
	}

	atom_widget *canvas = atom_canvas_add(parent, draw_cal_grid, g);
	if (!canvas || atom_on(canvas, ATOM_DESTROY, free_cal_grid, g) != 0) {
		atom_del(canvas);
		g_free(g);
		return NULL;
	}
	atom_expand(canvas, 1, 0);
	atom_min_size(canvas, 340, 254);
	atom_canvas_input_set(canvas, input_cal_grid, g);
	atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_DEFAULT);
	if (agenda->focus_day)
		atom_focus(canvas);
	return canvas;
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

static void toggle_settings(struct agenda *agenda)
{
	if (agenda->editing == EDIT_SETTINGS) {
		end_editing(agenda);
	} else {
		save_form(agenda);
		agenda->editing = EDIT_SETTINGS;
		agenda->picker = PICK_NONE;
		set_message(agenda, NULL);
		render_agenda(agenda);
	}
}

static void go_today(struct agenda *agenda)
{
	agenda->picker = PICK_NONE;
	if (agenda->editing == EDIT_SETTINGS)
		agenda->editing = EDIT_NONE;
	step_months(agenda, 0);
}

enum hdr_kind { HDR_GEAR, HDR_CLOSE, HDR_TITLE };

struct hdr_widget {
	struct agenda *agenda;
	enum hdr_kind kind;
	bool active;
	bool hovered;
	char *text;
};

static void free_hdr_widget(atom_widget *w, void *data)
{
	(void)w;
	struct hdr_widget *h = data;
	g_free(h->text);
	g_free(h);
}

static void draw_hdr_widget(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct hdr_widget *h = data;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_draw_fill(s, area, bg);

	int rad = atom_widget_px(canvas, 6);
	if (h->active)
		atom_draw_rrect(s, area, rad, cal_with_alpha(accent, 42));
	else if (h->hovered)
		atom_draw_rrect(s, area, rad, cal_with_alpha(fg, 26));

	if (h->kind == HDR_TITLE) {
		struct atom_font *f = atom_widget_font(canvas, ATOM_FONT_SANS, 13);
		if (f && h->text) {
			size_t len = strlen(h->text);
			int pad = atom_widget_px(canvas, 6);
			int avail = area.w - 2 * pad;
			int tw = atom_text_width(f, h->text, len);
			int tx = area.x + pad + (tw < avail ? (avail - tw) / 2 : 0);
			int ty = area.y + (area.h - f->line_h) / 2 + f->ascent;
			atom_color tc = h->hovered ? accent : cal_with_alpha(fg, 240);
			atom_text_draw_fit(s, f, tx, ty, h->text, len, avail, tc);
		}
		return;
	}

	float cx = area.x + area.w * 0.5f;
	float cy = area.y + area.h * 0.5f;
	float sc = (float)atom_widget_px(canvas, 100) / 100.0f;
	if (sc < 1.0f)
		sc = 1.0f;
	atom_color ic = h->active ? accent : (h->hovered ? fg : cal_with_alpha(fg, 210));

	if (h->kind == HDR_CLOSE) {
		/* Crisp window close X (two clean diagonal strokes) */
		float r = 5.2f * sc;
		float w = 2.0f * sc;
		float d1[4] = { cx - r, cy - r, cx + r, cy + r };
		float d2[4] = { cx + r, cy - r, cx - r, cy + r };
		atom_draw_polyline(s, d1, 2, w, ic);
		atom_draw_polyline(s, d2, 2, w, ic);
		/* Round endcaps so the X looks crisp like a native titlebar button */
		float cap = w * 0.48f;
		atom_draw_disc(s, cx - r, cy - r, cap, ic);
		atom_draw_disc(s, cx + r, cy + r, cap, ic);
		atom_draw_disc(s, cx + r, cy - r, cap, ic);
		atom_draw_disc(s, cx - r, cy + r, cap, ic);
	} else if (h->kind == HDR_GEAR) {
		/* Crisp 8-tooth vector gear with true transparent center hole */
		const float pi = 3.14159265f;
		float r_ring = 4.6f * sc;
		float ring_w = 1.9f * sc;
		float pts[66];
		for (int i = 0; i <= 32; i++) {
			float a = (2.0f * pi * i) / 32.0f;
			pts[i * 2] = cx + cosf(a) * r_ring;
			pts[i * 2 + 1] = cy + sinf(a) * r_ring;
		}
		atom_draw_polyline(s, pts, 33, ring_w, ic);
		float t_in = 5.0f * sc;
		float t_out = 7.4f * sc;
		float t_w = 2.2f * sc;
		for (int i = 0; i < 8; i++) {
			float a = (2.0f * pi * i) / 8.0f;
			float ca = cosf(a), sa = sinf(a);
			float seg[4] = {
				cx + ca * t_in, cy + sa * t_in,
				cx + ca * t_out, cy + sa * t_out
			};
			atom_draw_polyline(s, seg, 2, t_w, ic);
		}
	}
}

static bool input_hdr_widget(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	struct hdr_widget *h = data;
	struct agenda *agenda = h->agenda;
	if (!agenda)
		return false;

	if (in->type == ATOM_CANVAS_MOTION) {
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_POINTER);
		if (!h->hovered) {
			h->hovered = true;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_LEAVE) {
		if (h->hovered) {
			h->hovered = false;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_PRESS && in->button == ATOM_POINTER_LEFT) {
		if (agenda->pending == PENDING_NONE) {
			agenda->pending = h->kind == HDR_GEAR ? PENDING_SETTINGS :
				h->kind == HDR_CLOSE ? PENDING_CLOSE : PENDING_TODAY;
			atom_loop_defer(atom_main_loop(), run_pending, NULL);
		}
		return true;
	}
	return false;
}

static atom_widget *add_hdr_widget(atom_widget *parent, struct agenda *agenda,
	enum hdr_kind kind, const char *text, bool active, const char *tip)
{
	struct hdr_widget *h = g_new0(struct hdr_widget, 1);
	h->agenda = agenda;
	h->kind = kind;
	h->active = active;
	h->text = g_strdup(text);
	atom_widget *c = atom_canvas_add(parent, draw_hdr_widget, h);
	if (!c || atom_on(c, ATOM_DESTROY, free_hdr_widget, h) != 0) {
		atom_del(c);
		g_free(h->text);
		g_free(h);
		return NULL;
	}
	atom_canvas_input_set(c, input_hdr_widget, h);
	atom_canvas_cursor_set(c, ATOM_CANVAS_CURSOR_POINTER);
	if (kind == HDR_TITLE) {
		atom_expand(c, 1, 0);
		atom_min_size(c, 180, 28);
	} else {
		atom_min_size(c, 28, 28);
	}
	if (tip)
		atom_tooltip_set(c, tip);
	return c;
}

static void save_bool_setting(struct agenda *agenda, const char *key, bool val)
{
	json_object *values = json_object_new_object();
	json_object_object_add(values, key, json_object_new_boolean(val));
	save_values(agenda, values);
}

static void toggle_year_bar(struct agenda *agenda)
{
	agenda->show_year_bar = !agenda->show_year_bar;
	save_bool_setting(agenda, "showYearBar", agenda->show_year_bar);
	render_agenda(agenda);
}

static void toggle_life_bar(struct agenda *agenda)
{
	if (agenda->show_life_bar && agenda->birth_year > 0) {
		agenda->show_life_bar = false;
		save_bool_setting(agenda, "showLifeBar", false);
	} else {
		agenda->show_life_bar = true;
		save_bool_setting(agenda, "showLifeBar", true);
		if (agenda->birth_year <= 0) {
			edit_life(agenda);
			return;
		}
	}
	render_agenda(agenda);
}

static void toggle_week_numbers(struct agenda *agenda)
{
	agenda->show_week_numbers = !agenda->show_week_numbers;
	save_bool_setting(agenda, "showWeekNumbers", agenda->show_week_numbers);
	render_agenda(agenda);
}

struct pill_toggle {
	struct agenda *agenda;
	bool on;
	bool hovered;
	int pending_action;
};

static void free_pill_toggle(atom_widget *w, void *data)
{
	(void)w;
	g_free(data);
}

static void draw_pill_toggle(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct pill_toggle *t = data;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");

	struct atom_font *f = atom_widget_font(canvas, ATOM_FONT_SANS, 11);
	int pw = atom_widget_px(canvas, 36);
	int ph = atom_widget_px(canvas, 18);
	int gap = atom_widget_px(canvas, 6);
	int px = area.x + (area.w - pw) / 2;
	int py = area.y + (area.h - ph) / 2;
	int rad = ph / 2;
	int bw = atom_widget_px(canvas, 1);
	if (bw < 1)
		bw = 1;

	/* "On" left of pill, "Off" right of pill */
	if (f) {
		int ty = area.y + (area.h - f->line_h) / 2 + f->ascent;
		int on_w = atom_text_width(f, "On", 2);
		int on_x = px - gap - on_w;
		atom_color on_c = t->on ? accent : cal_with_alpha(fg, 100);
		atom_text_draw_fit(s, f, on_x, ty, "On", 2, on_w + 4, on_c);

		int off_w = atom_text_width(f, "Off", 3);
		int off_x = px + pw + gap;
		atom_color off_c = !t->on ? cal_with_alpha(fg, 220) : cal_with_alpha(fg, 100);
		atom_text_draw_fit(s, f, off_x, ty, "Off", 3, off_w + 4, off_c);
	}

	/* Pill track + border */
	struct atom_rect pill = { px, py, pw, ph };
	atom_color track_fill = t->on
		? accent
		: cal_with_alpha(fg, t->hovered ? 48 : 30);
	atom_color track_border = t->on
		? accent
		: cal_with_alpha(fg, t->hovered ? 120 : 80);
	atom_draw_rrect(s, pill, rad, track_fill);
	atom_draw_rrect_border(s, pill, rad, bw, track_border);

	/* Knob: left when On (On (*  ) Off), right when Off (On (  *) Off) */
	int pad = atom_widget_px(canvas, 3);
	int knob = ph - 2 * pad;
	if (knob < 6)
		knob = 6;
	int kx = t->on ? (px + pad) : (px + pw - pad - knob);
	struct atom_rect kr = { kx, py + pad, knob, knob };
	atom_draw_rrect(s, kr, knob / 2, t->on ? bg : cal_with_alpha(fg, 210));
}

static bool input_pill_toggle(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	struct pill_toggle *t = data;
	struct agenda *agenda = t->agenda;
	if (!agenda)
		return false;

	if (in->type == ATOM_CANVAS_MOTION) {
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_POINTER);
		if (!t->hovered) {
			t->hovered = true;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_LEAVE) {
		if (t->hovered) {
			t->hovered = false;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_PRESS && in->button == ATOM_POINTER_LEFT) {
		if (agenda->pending == PENDING_NONE) {
			agenda->pending = t->pending_action;
			atom_loop_defer(atom_main_loop(), run_pending, NULL);
		}
		return true;
	}
	return false;
}

static atom_widget *add_pill_toggle(atom_widget *parent, struct agenda *agenda,
	bool on, int pending_action)
{
	struct pill_toggle *t = g_new0(struct pill_toggle, 1);
	t->agenda = agenda;
	t->on = on;
	t->pending_action = pending_action;
	atom_widget *c = atom_canvas_add(parent, draw_pill_toggle, t);
	if (!c || atom_on(c, ATOM_DESTROY, free_pill_toggle, t) != 0) {
		atom_del(c);
		g_free(t);
		return NULL;
	}
	atom_min_size(c, 96, 24);
	atom_canvas_input_set(c, input_pill_toggle, t);
	atom_canvas_cursor_set(c, ATOM_CANVAS_CURSOR_POINTER);
	return c;
}

static void week_sunday_cb(atom_widget *button, void *data)
{
	(void)button;
	set_week_start(data, 0);
}

static void week_monday_cb(atom_widget *button, void *data)
{
	(void)button;
	set_week_start(data, 1);
}

static void settings_modal(atom_widget *parent, struct agenda *agenda)
{
	atom_widget *box = atom_box_add(parent, ATOM_VERTICAL);
	if (!box)
		return;
	atom_box_spacing_set(box, 8);
	atom_style(box, "card");
	atom_scope_key(box, 0, ATOM_KEY_ESC, cancel_editing, agenda);
	atom_style(atom_label_add(box, "Calendar settings"), "heading");

	atom_widget *r1 = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(r1, 8);
	atom_widget *l1 = atom_label_add(r1, "Year bar");
	atom_expand(l1, 1, 0);
	add_pill_toggle(r1, agenda, agenda->show_year_bar, PENDING_TOGGLE_YEAR);

	atom_widget *r2 = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(r2, 8);
	atom_widget *l2 = atom_label_add(r2, "Life bar");
	atom_expand(l2, 1, 0);
	button_add(r2, "Edit…", edit_life_button, agenda);
	bool life_on = agenda->show_life_bar && agenda->birth_year > 0;
	add_pill_toggle(r2, agenda, life_on, PENDING_TOGGLE_LIFE);

	atom_widget *r3 = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(r3, 8);
	atom_widget *l3 = atom_label_add(r3, "Week numbers");
	atom_expand(l3, 1, 0);
	add_pill_toggle(r3, agenda, agenda->show_week_numbers, PENDING_TOGGLE_WEEKS);

	atom_widget *r4 = atom_box_add(box, ATOM_HORIZONTAL);
	atom_box_spacing_set(r4, 6);
	atom_widget *l4 = atom_label_add(r4, "Start week on");
	atom_expand(l4, 1, 0);
	atom_widget *sun = button_add(r4, "Sunday", week_sunday_cb, agenda);
	atom_widget *mon = button_add(r4, "Monday", week_monday_cb, agenda);
	if (sun && agenda->week_start == 0)
		atom_style(sun, "accent");
	if (mon && agenda->week_start == 1)
		atom_style(mon, "accent");

	atom_widget *done_row = atom_box_add(box, ATOM_HORIZONTAL);
	atom_widget *sp_l = atom_label_add(done_row, "");
	atom_expand(sp_l, 1, 0);
	atom_widget *done = button_add(done_row, "Done", cancel_editing, agenda);
	if (done) {
		atom_style(done, "accent");
		atom_focus(done);
	}
	atom_widget *sp_r = atom_label_add(done_row, "");
	atom_expand(sp_r, 1, 0);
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

	atom_widget *fixed = section(body, agenda, false);
	atom_box_padding_set(fixed, 0);
	atom_widget *top = section(fixed, agenda, true);
	atom_widget *hdr = atom_box_add(top, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 4);
	add_hdr_widget(hdr, agenda, HDR_GEAR, NULL, agenda->editing == EDIT_SETTINGS, "Calendar settings");
	g_autofree char *today_str = clock_format(agenda->today, "dddd, MMMM d, yyyy");
	g_autofree char *today_banner = g_strdup_printf("Today is %s", today_str);
	atom_widget *today_btn = add_hdr_widget(hdr, agenda, HDR_TITLE, today_banner, false, "Return to today (t)");
	add_hdr_widget(hdr, agenda, HDR_CLOSE, NULL, false, "Close");
	atom_separator_add(top);

	if (agenda->editing == EDIT_SETTINGS) {
		progress_row(top, agenda, false, agenda->show_year_bar);
		progress_row(top, agenda, true, agenda->show_life_bar && agenda->birth_year > 0);
	} else {
		if (agenda->show_year_bar)
			progress_row(top, agenda, false, true);
		if (agenda->show_life_bar && agenda->birth_year > 0)
			progress_row(top, agenda, true, true);
	}

	/* Modal editors: sit under the header/bars while the month and day wait. */
	if (agenda->editing == EDIT_SETTINGS) {
		settings_modal(section(fixed, agenda, false), agenda);
		return true;
	}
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
	atom_widget *grid_canvas = calendar_grid(mid, agenda, events);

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
		atom_focus(agenda->focus_nav < 0 ? previous : agenda->focus_nav > 0 ? next : grid_canvas);
	agenda->focus_day = false;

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
	json_object *sy = member(entry, "showYearBar");
	agenda->show_year_bar = json_object_is_type(sy, json_type_boolean) ? json_object_get_boolean(sy) : true;
	json_object *sl = member(entry, "showLifeBar");
	agenda->show_life_bar = json_object_is_type(sl, json_type_boolean) ? json_object_get_boolean(sl) : true;
	json_object *sw = member(entry, "showWeekNumbers");
	agenda->show_week_numbers = json_object_is_type(sw, json_type_boolean) ? json_object_get_boolean(sw) : true;
	agenda->save = save;
	agenda->close = close;
	agenda->root = parent;
	atom_box_padding_set(parent, 0);
	if (atom_on(parent, ATOM_DESTROY, agenda_destroy, agenda) != 0) {
		agenda_destroy(NULL, agenda);
		return false;
	}
	open_agenda = agenda;
	clock_refresh_on_open();
	return render_agenda(agenda);
}

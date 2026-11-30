/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "clock-widget.h"
#include "calendar-widget.h"

#include <assert.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <tam.h>
#include <unistd.h>

static void expect_format(GDateTime *date, const char *pattern, const char *expected)
{
	g_autofree char *result = clock_format(date, pattern);
	assert(!strcmp(result, expected));
}


static void calendar_helpers(const char *dir)
{
	json_object *v = json_object_new_string(" 1980 ");
	assert(clock_birth_year(v, 2026) == 1980);
	json_object_put(v);
	v = json_object_new_int(1980);
	assert(clock_birth_year(v, 2026) == 1980);
	json_object_put(v);
	const char *bad_years[] = { "2027", "1905", "80", "19801", "198a", "" };
	for (size_t i = 0; i < G_N_ELEMENTS(bad_years); i++) {
		v = json_object_new_string(bad_years[i]);
		assert(clock_birth_year(v, 2026) == 0);
		json_object_put(v);
	}
	assert(clock_birth_year(NULL, 2026) == 0);
	assert(clock_life_expectancy(NULL) == 90);
	v = json_object_new_string("85");
	assert(clock_life_expectancy(v) == 85);
	json_object_put(v);
	const char *bad_spans[] = { "0", "151", "-5", "8.5", "x" };
	for (size_t i = 0; i < G_N_ELEMENTS(bad_spans); i++) {
		v = json_object_new_string(bad_spans[i]);
		assert(clock_life_expectancy(v) == 90);
		json_object_put(v);
	}
	assert(clock_year_progress(2026, 1, 1) == 0);
	assert(fabs(clock_year_progress(2024, 12, 31) - 365.0 / 366) < 1e-9);
	assert(clock_year_progress(2025, 2, 29) == 0);
	assert(fabs(clock_life_progress(45, 90) - 0.5) < 1e-9);
	assert(clock_life_progress(0, 90) == 0 && clock_life_progress(200, 90) == 0);
	assert(clock_life_progress(100, 90) == 1);

	const char *argv[4];
	assert(clock_journal_args("2024-02-29", true, argv) && !strcmp(argv[0], "add") &&
		!strcmp(argv[1], "--date") && !strcmp(argv[2], "2024-02-29") && !argv[3]);
	assert(clock_journal_args("2026-11-30", false, argv) && !strcmp(argv[0], "--date") && !argv[2]);
	assert(!clock_journal_args("2025-02-29", false, argv));
	assert(!clock_journal_args("2026-13-01", false, argv));
	assert(!clock_journal_args("--date", false, argv));

	assert(clock_meeting_url_ok("https://meet.example.com/abc-defg"));
	assert(clock_meeting_url_ok("HTTP://example.com/x?y=1&z=2"));
	assert(!clock_meeting_url_ok("javascript:alert(1)"));
	assert(!clock_meeting_url_ok("https://"));
	assert(!clock_meeting_url_ok("https://a b"));
	assert(!clock_meeting_url_ok("https://a\"b"));
	assert(!clock_meeting_url_ok("file:///etc/passwd"));
	char *long_url = g_strnfill(2049, 'a');
	memcpy(long_url, "https://", 8);
	assert(!clock_meeting_url_ok(long_url));
	long_url[2048] = 0;
	assert(clock_meeting_url_ok(long_url));
	g_free(long_url);

	assert(clock_time_ok("00:00") && clock_time_ok("23:59"));
	assert(!clock_time_ok("24:00") && !clock_time_ok("9:00") && !clock_time_ok("12:60"));

	GPtrArray *add = clock_add_args("m.py", "2026-12-01", "  -Standup ", false, "", "10:30", " Room 4 ");
	assert(add && !strcmp(g_ptr_array_index(add, 1), "add") &&
		!strcmp(g_ptr_array_index(add, 2), "--date=2026-12-01") &&
		!strcmp(g_ptr_array_index(add, 3), "--summary=-Standup") &&
		!strcmp(g_ptr_array_index(add, 4), "--start-time=09:00") &&
		!strcmp(g_ptr_array_index(add, 5), "--end-time=10:30") &&
		!strcmp(g_ptr_array_index(add, 6), "--location=Room 4") &&
		!g_ptr_array_index(add, 7));
	g_ptr_array_unref(add);
	add = clock_add_args("m.py", "2026-12-01", "Holiday", true, "bad", "bad", "");
	assert(add && !strcmp(g_ptr_array_index(add, 4), "--all-day") && !g_ptr_array_index(add, 5));
	g_ptr_array_unref(add);
	assert(!clock_add_args("m.py", "2026-12-01", "   ", false, NULL, NULL, NULL));
	assert(!clock_add_args("m.py", "2026-12-01", "x", false, "25:00", "10:00", NULL));
	assert(!clock_add_args("m.py", "2026-02-30", "x", true, NULL, NULL, NULL));
	char *long_title = g_strnfill(513, 'x');
	assert(!clock_add_args("m.py", "2026-12-01", long_title, true, NULL, NULL, NULL));
	g_free(long_title);

	json_object *events = json_tokener_parse("["
		"{\"summary\":\"Standup\",\"timeStr\":\"09:00 \u2013 09:15\",\"account\":\"Work\","
		"\"dateKey\":\"2026-12-01\",\"meetingUrl\":\"https://meet.example.com/x\","
		"\"location\":\"https://meet.example.com/x\"},"
		"{\"summary\":\"Holiday\",\"allDay\":true,\"account\":\"Home\","
		"\"dateKey\":\"2026-11-30\",\"endDateKey\":\"2026-12-02\",\"location\":\"Beach\"}]");
	g_autofree char *md = clock_agenda_markdown(events, "2026-12-01", NULL);
	assert(!strcmp(md, "### Tuesday, December 1, 2026\n\n"
		"- **09:00 \u2013 09:15**: Standup ([Join](https://meet.example.com/x))\n"
		"- **All Day**: Holiday \u2014 Beach\n"));
	g_autofree char *home = clock_agenda_markdown(events, "2026-12-01", "Home");
	assert(!strcmp(home, "### Tuesday, December 1, 2026\n\n- **All Day**: Holiday \u2014 Beach\n"));
	g_autofree char *none = clock_agenda_markdown(events, "2026-12-05", NULL);
	assert(!strcmp(none, "### Saturday, December 5, 2026\n\n_No events scheduled._\n"));
	assert(!clock_agenda_markdown(events, "bad", NULL));
	json_object_put(events);

	g_autofree char *file = g_build_filename(dir, "settings.json", NULL);
	json_object *doc = json_tokener_parse("{\"version\":1,\"entries\":{\"fred.clock\":"
		"{\"id\":\"fred.clock\",\"format\":\"HH:mm\"},\"other\":{\"kept\":true}}}");
	json_object *values = json_tokener_parse("{\"birthYear\":1980,\"lifeExpectancy\":85,"
		"\"weekStartDay\":\"sunday\",\"id\":\"evil\"}");
	assert(clock_save_settings(file, doc, values));
	assert(!clock_save_settings(file, doc, NULL));
	json_object_put(values);
	json_object_put(doc);
	json_object *saved = json_object_from_file(file);
	json_object *entries = NULL, *entry = NULL, *field = NULL;
	assert(json_object_object_get_ex(saved, "entries", &entries) &&
		json_object_object_get_ex(entries, "fred.clock", &entry));
	assert(json_object_object_get_ex(entry, "birthYear", &field) && json_object_get_int(field) == 1980);
	assert(json_object_object_get_ex(entry, "format", &field) && !strcmp(json_object_get_string(field), "HH:mm"));
	assert(json_object_object_get_ex(entry, "id", &field) && !strcmp(json_object_get_string(field), "fred.clock"));
	assert(clock_week_start(entry) == 0);
	assert(json_object_object_get_ex(entries, "other", &field));
	json_object_put(saved);
	assert(g_unlink(file) == 0);
}

int main(void)
{
	g_autoptr(GDateTime) date = g_date_time_new_utc(2021, 1, 1, 13, 7, 0);
	expect_format(date, "dddd HH:mm", "Friday 13:07");
	expect_format(date, "ddd d MMM h:mm AP", "Fri 1 Jan 1:07 PM");
	expect_format(date, "d MMMM 'W'ww yyyy", "1 January W53 2021");
	expect_format(date, "'Year:' yyyy, ''yy hh:mm 'AP'", "Year: 2021, '21 13:07 AP");

	json_object *doc = json_tokener_parse(
		"{\"version\":1,\"entries\":{\"fred.clock\":{\"format\":\"yyyy-MM-dd HH:mm\","
		"\"formatAlt\":\"'Custom' HH:mm\",\"weekStartDay\":\"Sun\"},\"other\":{\"kept\":true}}}");
	json_object *entries = NULL, *entry = NULL;
	assert(json_object_object_get_ex(doc, "entries", &entries));
	assert(json_object_object_get_ex(entries, "fred.clock", &entry));
	assert(clock_week_start(entry) == 0);
	assert(!strcmp(clock_next_format(entry), "'Custom' HH:mm"));

	json_object *events = json_tokener_parse("["
		"{\"allDay\":true,\"startTs\":0,\"endTs\":9999},"
		"{\"summary\":\"Later\",\"startTs\":2200,\"endTs\":2800},"
		"{\"summary\":\"Soon\",\"startTs\":1600,\"endTs\":1800,"
		"\"dateKey\":\"2020-12-31\",\"endDateKey\":\"2021-01-02\"}]");
	g_autofree char *soon = clock_countdown(events, 1000, 10);
	g_autofree char *now = clock_countdown(events, 1650, 60);
	g_autofree char *disabled = clock_countdown(events, 1650, 0);
	assert(!strcmp(soon, "Soon in 10m"));
	assert(!strcmp(now, "Soon now") && !*disabled);
	assert(clock_event_on_day(json_object_array_get_idx(events, 2), "2021-01-01"));
	assert(!clock_event_on_day(json_object_array_get_idx(events, 2), "2021-01-03"));
	json_object_put(events);

	g_autofree char *dir = g_dir_make_tmp("tam-dock-clock-XXXXXX", NULL);
	assert(dir);
	g_autofree char *file = g_build_filename(dir, "events.json", NULL);
	assert(!clock_read_cache(dir));
	assert(tam_fs_write_atomic(file, "{", 1, 0, 0600) == 0);
	assert(!clock_read_cache(dir));
	assert(tam_fs_write_atomic(file, "{\"events\":[]}", 13, 0, 0600) == 0);
	json_object *cache = clock_read_cache(dir);
	assert(cache);
	json_object_put(cache);
	int fd = open(file, O_WRONLY);
	assert(fd >= 0 && ftruncate(fd, 4 * 1024 * 1024 + 1) == 0);
	close(fd);
	assert(!clock_read_cache(dir));
	assert(clock_save_format(file, doc, clock_next_format(entry)));
	json_object_put(doc);
	/* Non-object entries must be replaced safely rather than crashing json-c. */
	json_object *bad = json_tokener_parse("{\"version\":1,\"entries\":[]}");
	assert(clock_save_format(file, bad, "12h"));
	json_object_put(bad);
	g_autofree char *saved_bad = tam_fs_read(file, 4096, NULL);
	assert(saved_bad && strstr(saved_bad, "\"fred.clock\""));
	/* Restore the normal save check. */
	doc = json_tokener_parse("{\"version\":1,\"entries\":{\"preview.other\":{\"kept\":true},"
		"\"fred.clock\":{\"format\":\"24h\",\"customFormat\":\"'Custom' HH:mm\","
		"\"weekStartDay\":\"Sun\"}}}");
	entry = json_object_object_get(json_object_object_get(doc, "entries"), "fred.clock");
	assert(clock_save_format(file, doc, clock_next_format(entry)));
	json_object_put(doc);
	g_autofree char *saved = tam_fs_read(file, 4096, NULL);
	assert(saved && strstr(saved, "'Custom' HH:mm") && strstr(saved, "\"kept\":true") &&
		strstr(saved, "\"weekStartDay\":\"Sun\""));
	calendar_helpers(dir);
	assert(g_unlink(file) == 0 && g_rmdir(dir) == 0);
	return 0;
}

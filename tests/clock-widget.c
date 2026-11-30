/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "clock-widget.h"

#include <assert.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <tam.h>
#include <unistd.h>

static void expect_format(GDateTime *date, const char *pattern, const char *expected)
{
	g_autofree char *result = clock_format(date, pattern);
	assert(!strcmp(result, expected));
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
	g_autofree char *saved = tam_fs_read(file, 4096, NULL);
	assert(saved && strstr(saved, "'Custom' HH:mm") && strstr(saved, "\"kept\":true") &&
		strstr(saved, "\"weekStartDay\":\"Sun\""));
	assert(g_unlink(file) == 0 && g_rmdir(dir) == 0);
	return 0;
}

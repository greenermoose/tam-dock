/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the private model and cache without a display or network. */
#include "../src/weather-widget.c"
#include <assert.h>

static dock_json *fixture(const char *text)
{
	dock_json *object = forecast_parse(text, strlen(text));
	assert(object);
	return object;
}

static void unexpected_reply(tam_exec_result_t *result, void *data)
{
	(void)result;
	(void)data;
	assert(!"Superseded request called back");
}

int main(void)
{
	assert(zip_code("04086") && zip_code("04086-1000") && !zip_code("0408x"));
	assert(!coordinates(91, 0) && !coordinates(1, NAN) && coordinates(0, -180));
	assert(forecast_parse("{} extra", 8) == NULL);
	g_autofree char *coords = coordinate_text(0.0, -72.5);
	assert(!strcmp(coords, "0,-72.5"));

	/* Bar glyphs are the stock Nerd Font icons, never plain Unicode
	 * symbols that tam-atom's fonts lack. */
	assert(!strcmp(condition(3, true).day, "") && !strcmp(condition(119, false).day, ""));
	assert(!strcmp(condition(0, true).day, "") && !strcmp(condition(0, true).night, ""));
	assert(!strcmp(condition(2, true).night, "") && !strcmp(condition(95, true).day, ""));
	assert(!strcmp(condition(317, false).day, "") && !strcmp(condition(NAN, true).day, ""));
	for (int code = -1; code <= 400; code++)
		for (int meteo = 0; meteo < 2; meteo++) {
			struct condition c = condition(code, meteo);
			gunichar glyphs[] = {g_utf8_get_char(c.day), g_utf8_get_char(c.night)};
			for (size_t i = 0; i < G_N_ELEMENTS(glyphs); i++)
				assert(glyphs[i] >= 0xe000 && glyphs[i] <= 0xf8ff);
		}

	data[FORECAST] = fixture("{\"utc_offset_seconds\":3600,"
		"\"hourly\":{\"time\":[\"2026-01-01T00:00\",\"2026-01-01T02:00\","
		"\"2026-01-01T01:00\",\"2026-01-03T01:00\"],"
		"\"temperature_2m\":[1,2,3,4]},"
		"\"daily\":{\"sunrise\":[\"2026-01-01T01:30\"]}}");
	assert(valid_payload(FORECAST, data[FORECAST]));
	struct forecast_row rows[260];
	assert(hourly_rows(rows, 1767226800) == 3);
	assert(rows[0].index == 2 && !rows[0].solar && rows[1].solar == 1 && rows[2].index == 1);

	struct panel chart = {0};
	page = &chart;
	populate_panel_data(1767226800);
	assert(chart.hourly_low == 2 && chart.hourly_high == 3);
	assert(chart.hourly_count == 3 && chart.hourly[0].temp_val == 3);
	assert(chart.hourly[1].is_solar && isnan(chart.hourly[1].temp_val));
	assert(chart.hourly[2].temp_val == 2);

	dock_json *hourly = key(data[FORECAST], "hourly");
	dock_json_object_add(hourly, "temperature_2m", dock_json_parse("[null,null,5]"));
	populate_panel_data(1767226800);
	assert(chart.hourly_low == 5 && chart.hourly_high == 5);
	assert(chart.hourly[0].temp_val == 5 && isnan(chart.hourly[2].temp_val));
	dock_json_object_add(hourly, "temperature_2m", NULL);
	populate_panel_data(1767226800);
	assert(!isfinite(chart.hourly_low));
	dock_json_object_add(hourly, "temperature_2m", dock_json_parse("[1,2,3,4]"));
	page = NULL;

	data[REPORT] = fixture("{\"current_condition\":[{\"temp_C\":\"0\"}],"
		"\"nearest_area\":[{\"country\":[{\"value\":\"United States\"}]}]}");
	assert(imperial());
	unit = -1;
	g_autofree char *metric = temperature(0);
	assert(!imperial() && !strcmp(metric, "0°C"));
	unit = 1;
	g_autofree char *fahrenheit = temperature(0);
	assert(!strcmp(fahrenheit, "32°F"));

	g_autofree char *dir = g_dir_make_tmp("dock-weather.XXXXXX", NULL);
	assert(dir);
	native_cache = dir;
	g_autofree char *saved = g_build_filename(dir, CACHE_FILE, NULL);
	location_path = g_build_filename(dir, "location.json", NULL);
	query = g_strdup("0,-72.5");
	offline = true;
	timestamps[REPORT] = timestamps[FORECAST] = g_get_real_time() / 1000 - 3600000;
	assert(strstr(forecast_status(g_get_real_time()), "outdated"));
	save_cache();
	dock_json *old = data[REPORT];
	request_finished(REPORT, NULL);
	assert(data[REPORT] == old && failed[REPORT] && retries[REPORT] == 1);

	g_clear_pointer(&data[REPORT], dock_json_put);
	g_clear_pointer(&data[FORECAST], dock_json_put);
	timestamps[REPORT] = timestamps[FORECAST] = 0;
	load_cache(dir);
	assert(data[REPORT] && data[FORECAST]);
	assert(chmod(saved, 0644) == 0);
	g_clear_pointer(&data[REPORT], dock_json_put);
	timestamps[REPORT] = 0;
	load_cache(dir);
	assert(!data[REPORT]);

	const char *location = "{\"name\":\"New city\",\"latitude\":3,\"longitude\":4}";
	assert(tam_fs_write_atomic(location_path, location, strlen(location), 0, 0600) == 0);
	tam_loop_t *loop = atom_main_loop();
	assert(loop);
	const char *args[] = {"/usr/bin/true", NULL};
	jobs[FORECAST] = forecast_start(args, 1000, 4096, false, unexpected_reply, NULL);
	assert(jobs[FORECAST]);
	reload_location();
	assert(!jobs[FORECAST]);
	tam_loop_iterate(loop, 0);
	assert(!strcmp(query, "3,4") && !data[FORECAST] && !failed[REPORT]);
	assert(strstr(weather_tooltip(), "Current conditions unavailable"));
	assert(unlink(location_path) == 0 && unlink(saved) == 0 && rmdir(dir) == 0);
	native_cache = NULL;
	weather_stop();
	puts("weather model, cache and location checks passed");
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "weather-widget.h"
#include <tam.h>
#include <glib.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_FILE "weather-cache.json"
enum { REPORT_LIMIT = 256 * 1024, FORECAST_LIMIT = 128 * 1024,
	SEARCH_LIMIT = 64 * 1024, CACHE_LIMIT = 512 * 1024, TEXT_LIMIT = 256 };
enum request { REPORT, FORECAST, SEARCH, SAVE, NOTICE, MAP, REQUEST_COUNT };

struct location {
	char *name;
	double lat, lon;
	bool pinned;
};

enum { FORECAST_HOURS = 48 };
struct temperature_curve {
	double values[FORECAST_HOURS];
	double low, high;
};

struct panel {
	struct temperature_curve curve;
	bool daily, editing;
	atom_widget *facts, *rows, *status, *map;
	atom_widget *editor, *entry, *choices, *editor_status, *edit;
};

static const char *const cache_keys[] = {"report", "dailyForecast"};
static tam_loop_t *loop;
static tam_exec_proc_t *jobs[REQUEST_COUNT];
static int pump_timer;
static struct panel *page;
static struct location place, choices[5];
static char *query, *location_path, *native_cache, *stock_cache;
static char *label, *summary, *tooltip, *notice;
static json_object *data[2];
static gint64 timestamps[2], due[2];
static unsigned retries[2];
static int refresh_minutes = 15, unit;
static gint64 display_minute;
static bool enabled, offline, failed[2];
static void (*changed_cb)(void);
static void publish(void);
static void reload_location(void);

static json_object *key(json_object *object, const char *name)
{
	json_object *value = NULL;
	json_object_object_get_ex(object, name, &value);
	return value;
}

static json_object *at(json_object *array, size_t i)
{
	return json_object_is_type(array, json_type_array) ?
		json_object_array_get_idx(array, i) : NULL;
}

static size_t count(json_object *array, size_t limit)
{
	return json_object_is_type(array, json_type_array) ?
		MIN(json_object_array_length(array), limit) : 0;
}

static const char *str(json_object *value)
{
	return json_object_is_type(value, json_type_string) ? json_object_get_string(value) : "";
}

static double number(json_object *value)
{
	if (json_object_is_type(value, json_type_double) ||
	    json_object_is_type(value, json_type_int))
		return json_object_get_double(value);
	const char *s = str(value);
	char *end;
	double result = g_ascii_strtod(s, &end);
	return end != s && !*end ? result : NAN;
}

static char *plain(const char *s)
{
	g_autofree char *valid = g_utf8_make_valid(s, strnlen(s, TEXT_LIMIT));
	for (char *p = valid; *p; p++)
		if ((unsigned char)*p < 32 || *p == 127)
			*p = ' ';
	return g_strdup(g_strstrip(valid));
}

static json_object *parse(const char *bytes, size_t n)
{
	if (!bytes || !n || memchr(bytes, 0, n))
		return NULL;
	json_tokener *tok = json_tokener_new_ex(32);
	json_tokener_set_flags(tok, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
	json_object *result = json_tokener_parse_ex(tok, bytes, (int)n);
	if (json_tokener_get_error(tok) != json_tokener_success ||
	    !json_object_is_type(result, json_type_object)) {
		json_object_put(result);
		result = NULL;
	}
	json_tokener_free(tok);
	return result;
}

static bool coordinates(double lat, double lon)
{
	return fabs(lat) <= 90 && fabs(lon) <= 180;
}

static char *coordinate_text(double lat, double lon)
{
	char a[G_ASCII_DTOSTR_BUF_SIZE], b[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(a, sizeof(a), "%.8f", lat == 0 ? 0 : lat);
	g_ascii_formatd(b, sizeof(b), "%.8f", lon == 0 ? 0 : lon);
	char *parts[] = {a, b};
	for (size_t i = 0; i < G_N_ELEMENTS(parts); i++) {
		char *end = parts[i] + strlen(parts[i]) - 1;
		while (*end == '0') *end-- = '\0';
		if (*end == '.') *end = '\0';
	}
	return g_strdup_printf("%s,%s", a, b);
}

static json_object *read_json(int dir, const char *name, size_t cap, bool private)
{
	int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat st;
	json_object *result = NULL;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
	    !(st.st_mode & (private ? 077 : 022)) && st.st_size <= (off_t)cap) {
		g_autofree char *buf = g_malloc(cap + 1);
		size_t n = 0;
		while (n <= cap) {
			ssize_t got = read(fd, buf + n, cap + 1 - n);
			if (got < 0 && errno == EINTR)
				continue;
			if (got == 0) result = parse(buf, n);
			if (got <= 0) break;
			n += (size_t)got;
		}
	}
	close(fd);
	return result;
}

static int cache_dir(const char *path)
{
	if (!path)
		return -1;
	int fd = open(path, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd >= 0 && (fstat(fd, &st) < 0 || st.st_uid != getuid() || (st.st_mode & 077))) {
		close(fd);
		return -1;
	}
	return fd;
}

static bool valid_payload(enum request source, json_object *payload)
{
	if (source == REPORT)
		return isfinite(number(key(at(key(payload, "current_condition"), 0), "temp_C")));
	json_object *hourly = key(payload, "hourly");
	double offset = number(key(payload, "utc_offset_seconds"));
	return !json_object_get_boolean(key(payload, "error")) &&
		fabs(offset) <= 86400 && count(key(hourly, "time"), 1) &&
		count(key(hourly, "temperature_2m"), 1);
}

static void load_cache(const char *path)
{
	int dir = cache_dir(path);
	if (dir < 0)
		return;
	json_object *cache = read_json(dir, CACHE_FILE, CACHE_LIMIT, true);
	close(dir);
	if (number(key(cache, "version")) == 1 &&
	    json_object_is_type(key(cache, "locationQuery"), json_type_string) &&
	    !strcmp(str(key(cache, "locationQuery")), query)) {
		for (int i = REPORT; i <= FORECAST; i++) {
			json_object *entry = key(cache, cache_keys[i]);
			json_object *payload = key(entry, "data");
			double stamp = number(key(entry, "updatedAt"));
			if (stamp > timestamps[i] && stamp < (double)G_MAXINT64 &&
			    stamp <= g_get_real_time() / 1000.0 + 60000 && valid_payload(i, payload)) {
				json_object_put(data[i]);
				data[i] = json_object_get(payload);
				timestamps[i] = (gint64)stamp;
			}
		}
	}
	json_object_put(cache);
}

static void save_cache(void)
{
	if (!native_cache || !tam_fs_mkdir_p(native_cache, 0700))
		return;
	int dir = cache_dir(native_cache);
	if (dir < 0)
		return;
	struct stat st;
	int status = fstatat(dir, CACHE_FILE, &st, AT_SYMLINK_NOFOLLOW);
	if ((status == 0 && (!S_ISREG(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077))) ||
	    (status < 0 && errno != ENOENT)) {
		close(dir);
		return;
	}

	json_object *cache = json_object_new_object();
	json_object_object_add(cache, "version", json_object_new_int(1));
	json_object_object_add(cache, "locationQuery", json_object_new_string(query));
	for (int i = REPORT; i <= FORECAST; i++) {
		json_object *entry = data[i] ? json_object_new_object() : NULL;
		if (entry) {
			json_object_object_add(entry, "data", json_object_get(data[i]));
			json_object_object_add(entry, "updatedAt", json_object_new_int64(timestamps[i]));
		}
		json_object_object_add(cache, cache_keys[i], entry);
	}
	const char *bytes = json_object_to_json_string_ext(cache, JSON_C_TO_STRING_PLAIN);
	size_t length = strlen(bytes);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *tmp = g_strdup_printf(".weather-%s", uuid);
	int fd = length <= CACHE_LIMIT ? openat(dir, tmp,
		O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
	if (fd >= 0) {
		size_t n = 0;
		while (n < length) {
			ssize_t written = write(fd, bytes + n, length - n);
			if (written < 0 && errno == EINTR) continue;
			if (written <= 0) break;
			n += (size_t)written;
		}
		bool ok = n == length && fsync(fd) == 0;
		if (close(fd) == 0 && ok && renameat(dir, tmp, dir, CACHE_FILE) == 0)
			tam_fs_sync_dirat(dir, ".");
		else
			unlinkat(dir, tmp, 0);
	}
	json_object_put(cache);
	close(dir);
}

static json_object *area(void)
{
	return at(key(data[REPORT], "nearest_area"), 0);
}

static const char *area_text(const char *field)
{
	return str(key(at(key(area(), field), 0), "value"));
}

static bool imperial(void)
{
	if (unit) return unit > 0;
	const char *country = area_text("country");
	if (*country) {
		const char *const countries[] = {"us", "usa", "United States",
			"United States of America", "Liberia", "Myanmar", "Burma"};
		for (size_t i = 0; i < G_N_ELEMENTS(countries); i++)
			if (!g_ascii_strcasecmp(country, countries[i])) return true;
		return false;
	}
	const char *locale = g_getenv("LC_ALL");
	if (!locale || !*locale) locale = g_getenv("LC_MEASUREMENT");
	if (!locale || !*locale) locale = g_getenv("LANG");
	return locale && (g_str_has_prefix(locale, "en_US") ||
		g_str_has_prefix(locale, "en_LR") || g_str_has_prefix(locale, "my"));
}

struct condition { const char *description, *day, *night; };

/* The stock widget's bar glyphs, by wttr.in code (fred.weather Model.js
 * iconForCode). They are Nerd Font weather and Font Awesome icons, which
 * tam-atom's Nerd Font fallback covers; plain Unicode weather symbols such
 * as U+2601 are in none of its fonts. */
static const char *stock_icon(int code, bool night)
{
	switch (code) {
	case 113: return night ? "" : "";
	case 116: return night ? "" : "";
	case 119: case 122: return "";
	case 143: case 248: case 260: return night ? "" : "";
	case 176: case 263: case 353: return night ? "" : "";
	case 179: case 227: case 230: case 323: case 326: case 368: return night ? "" : "";
	case 182: case 185: case 281: case 284: case 311: case 314:
	case 317: case 320: case 350: case 362: case 365: case 374: case 377: return "";
	case 200: case 386: case 389: case 392: case 395: return "";
	case 266: case 293: case 296: case 299: case 302: case 305: case 308: case 356: case 359: return "";
	case 329: case 332: case 335: case 338: case 371: return "";
	default: return "";
	}
}

/* Open-Meteo WMO codes as the stock widget maps them (iconForOpenMeteoCode). */
static int wttr_code(int code)
{
	switch (code) {
	case 0: return 113;
	case 1: case 2: return 116;
	case 3: return 119;
	case 45: case 48: return 143;
	case 51: case 53: case 55: case 56: case 57: case 61: return 266;
	case 63: case 65: case 66: case 67: case 80: case 81: case 82: return 308;
	case 71: case 73: case 75: case 77: case 85: case 86: return 338;
	case 95: case 96: case 99: return 389;
	default: return 119;
	}
}

static struct condition condition(double code, bool meteo)
{
	int wttr = !isfinite(code) || code < 0 || code > 1000 ? 113 :
		meteo ? wttr_code((int)code) : (int)code;
	const char *day = stock_icon(wttr, false), *night = stock_icon(wttr, true);
	if ((meteo && code == 0) || (!meteo && code == 113))
		return (struct condition){"Clear", day, night};
	if ((meteo && code > 0 && code <= 3) || (!meteo && code >= 116 && code <= 122))
		return (struct condition){"Cloudy", day, night};
	if ((meteo && (code == 45 || code == 48)) || (!meteo && (code == 143 || code == 248 || code == 260)))
		return (struct condition){"Fog", day, night};
	if ((meteo && code >= 95) || (!meteo && (code == 200 || code >= 386)))
		return (struct condition){"Thunderstorms", day, night};
	if ((meteo && ((code >= 71 && code <= 77) || code == 85 || code == 86)) ||
	    (!meteo && ((code >= 320 && code <= 338) || code == 179 || code == 227 || code == 230)))
		return (struct condition){"Snow", day, night};
	if (isfinite(code) && code >= 0)
		return (struct condition){"Rain", day, night};
	return (struct condition){"Weather", day, night};
}

static char *measure(double value, const char *suffix)
{
	return isfinite(value) && fabs(value) < 100000 ?
		g_strdup_printf("%.0f%s", round(value), suffix) : g_strdup("—");
}

static char *temperature(double c)
{
	bool use_f = imperial();
	return measure(use_f ? c * 1.8 + 32 : c, use_f ? "°F" : "°C");
}

static char *chance(double percent)
{
	return percent >= 0 && percent <= 100 ? measure(percent, "%") : g_strdup("—");
}

static char *precipitation(double mm)
{
	if (!isfinite(mm) || mm < 0 || mm > 10000) return g_strdup("—");
	return imperial() ? g_strdup_printf("%.2f in", mm * 0.0393701) :
		g_strdup_printf("%.1f mm", mm);
}

static char *place_label(void)
{
	g_autofree char *city = plain(place.name && *place.name ? place.name : area_text("areaName"));
	g_autofree char *region = plain(area_text("region"));
	if (*city && *region && !strchr(city, ',') && g_ascii_strcasecmp(city, region))
		return g_strdup_printf("%s, %s", city, region);
	return g_strdup(*city ? city : "Weather");
}

static json_object *daily(const char *field, size_t index)
{
	return at(key(key(data[FORECAST], "daily"), field), index);
}

static char *local_iso(gint64 now)
{
	double offset = number(key(data[FORECAST], "utc_offset_seconds"));
	g_autoptr(GDateTime) dt = fabs(offset) <= 86400 ?
		g_date_time_new_from_unix_utc(now + (gint64)offset) :
		g_date_time_new_from_unix_local(now);
	return g_date_time_format(dt, "%Y-%m-%dT%H");
}

struct conditions {
	struct condition weather;
	double temp, feels, humidity, wind, direction;
	bool night;
	char *description;
};

static struct conditions current(void)
{
	json_object *meteo = key(data[FORECAST], "current");
	json_object *wttr = at(key(data[REPORT], "current_condition"), 0);
	bool use_meteo = isfinite(number(key(meteo, "temperature_2m"))) && (place.pinned || !wttr);
	json_object *source = use_meteo ? meteo : wttr;
	struct conditions result = {
		.weather = condition(number(key(source, use_meteo ? "weather_code" : "weatherCode")), use_meteo),
		.temp = number(key(source, use_meteo ? "temperature_2m" : "temp_C")),
		.feels = number(key(source, use_meteo ? "apparent_temperature" : "FeelsLikeC")),
		.humidity = number(key(source, use_meteo ? "relative_humidity_2m" : "humidity")),
		.wind = number(key(source, use_meteo ? "wind_speed_10m" : "windspeedKmph")),
		.direction = number(key(source, use_meteo ? "wind_direction_10m" : "winddirDegree")),
		.night = use_meteo && number(key(source, "is_day")) == 0,
		.description = plain(str(key(at(key(wttr, "weatherDesc"), 0), "value")))
	};
	if (use_meteo || !*result.description) {
		g_free(result.description);
		result.description = g_strdup(result.weather.description);
	}
	return result;
}

static char *briefing(const struct conditions *today, const char *location)
{
	g_autofree char *day = local_iso(g_get_real_time() / G_USEC_PER_SEC);
	size_t slot = 0, length = count(key(key(data[FORECAST], "daily"), "time"), 10);
	while (slot < length && strncmp(str(daily("time", slot)), day, 10) < 0) slot++;
	GString *text = g_string_new(NULL);
	g_string_append_printf(text, "Weather report for %s", location);
	if (isfinite(today->temp)) {
		g_autofree char *temp = temperature(today->temp);
		g_autofree char *feels = temperature(today->feels);
		g_autofree char *humidity = chance(today->humidity);
		g_autofree char *wind = measure(imperial() ? today->wind * 0.621371 : today->wind,
			imperial() ? " mph" : " km/h");
		const char *const directions[] = {"N","NNE","NE","ENE","E","ESE","SE","SSE",
			"S","SSW","SW","WSW","W","WNW","NW","NNW"};
		const char *direction = today->direction >= 0 && today->direction <= 360 ?
			directions[(unsigned)round(today->direction / 22.5) % 16] : "";
		g_string_append_printf(text, "\n%s · %s\nFeels like %s · Humidity %s · Wind %s %s",
			today->description, temp, feels, humidity, wind, direction);
	} else {
		g_string_append(text, "\nCurrent conditions unavailable");
	}
	for (size_t i = slot; i < length && i < slot + 2; i++) {
		g_autofree char *hi = temperature(number(daily("temperature_2m_max", i)));
		g_autofree char *lo = temperature(number(daily("temperature_2m_min", i)));
		g_autofree char *rain = chance(number(daily("precipitation_probability_max", i)));
		g_string_append_printf(text, "\n%s · %s · High %s · Low %s · Precipitation %s",
			i == slot ? "Today" : "Tomorrow",
			condition(number(daily("weather_code", i)), true).description, hi, lo, rain);
	}
	return g_string_free(text, false);
}

struct forecast_row {
	char time[17];
	int solar;
	size_t index;
};

static bool time_in_range(const char *time, const char *start, const char *end)
{
	return strlen(time) >= 16 && time[10] == 'T' && time[13] == ':' &&
		strncmp(time, start, 13) >= 0 && strncmp(time, end, 13) < 0;
}

static gint compare_rows(gconstpointer a, gconstpointer b)
{
	return strcmp(((const struct forecast_row *)a)->time,
		((const struct forecast_row *)b)->time);
}

static void wrapped(atom_widget *parent, const char *text)
{
	atom_widget *row = atom_label_add(parent, text);
	atom_label_wrap_set(row, true);
}

static size_t hourly_rows(struct forecast_row rows[260], gint64 now)
{
	g_autofree char *start = local_iso(now);
	g_autofree char *end = local_iso(now + FORECAST_HOURS * 3600);
	json_object *hourly = key(data[FORECAST], "hourly");
	json_object *times = key(hourly, "time");
	size_t used = 0;
	for (size_t i = 0; i < count(times, 240); i++) {
		const char *time = str(at(times, i));
		if (time_in_range(time, start, end)) {
			rows[used] = (struct forecast_row){.index = i};
			memcpy(rows[used++].time, time, 16);
		}
	}
	for (size_t i = 0; i < 10; i++) {
		for (int solar = 1; solar <= 2; solar++) {
			const char *time = str(daily(solar == 1 ? "sunrise" : "sunset", i));
			if (time_in_range(time, start, end)) {
				rows[used] = (struct forecast_row){.solar = solar};
				memcpy(rows[used++].time, time, 16);
			}
		}
	}
	qsort(rows, used, sizeof(rows[0]), compare_rows);
	return used;
}

/* Provider times are local wall-clock values. Parse them against a common
 * UTC origin so their spacing agrees with the hourly list across midnight. */
static gint64 forecast_hour(const char *time)
{
	char iso[21];
	g_snprintf(iso, sizeof(iso), "%.16s:00Z", time);
	g_autoptr(GDateTime) hour = g_date_time_new_from_iso8601(iso, NULL);
	return hour ? g_date_time_to_unix(hour) : G_MININT64;
}

static struct temperature_curve hourly_curve(const struct forecast_row *rows, size_t used,
	json_object *temperatures, gint64 now)
{
	struct temperature_curve curve = {.low = INFINITY, .high = -INFINITY};
	for (size_t i = 0; i < G_N_ELEMENTS(curve.values); i++)
		curve.values[i] = NAN;
	g_autofree char *start = local_iso(now);
	g_autofree char *start_time = g_strconcat(start, ":00", NULL);
	gint64 origin = forecast_hour(start_time);
	for (size_t i = 0; i < used; i++) {
		if (rows[i].solar)
			continue;
		double value = number(at(temperatures, rows[i].index));
		gint64 time = forecast_hour(rows[i].time);
		if (time == G_MININT64 || origin == G_MININT64 || time < origin ||
		    (time - origin) % 3600 || fabs(value) >= 100000 || !isfinite(value))
			continue;
		gint64 slot = (time - origin) / 3600;
		if (slot < FORECAST_HOURS && !isfinite(curve.values[slot])) {
			curve.values[slot] = value;
			curve.low = MIN(curve.low, value);
			curve.high = MAX(curve.high, value);
		}
	}
	return curve;
}

static void draw_temperature_curve(atom_widget *canvas, struct atom_surface *surface,
	struct atom_rect area, void *data)
{
	const struct temperature_curve *curve = data;
	int inset = atom_widget_px(canvas, 6);
	int width = area.w - 2 * inset, height = area.h - 2 * inset;
	if (width <= 0 || height <= 0)
		return;
	atom_draw_rrect(surface, area, atom_widget_px(canvas, 4), atom_widget_color(canvas, "bg"));
	atom_color color = atom_widget_color(canvas, "accent");
	float points[FORECAST_HOURS * 2];
	size_t run = 0;
	for (size_t i = 0; i <= G_N_ELEMENTS(curve->values); i++) {
		if (i == G_N_ELEMENTS(curve->values) || !isfinite(curve->values[i])) {
			if (run > 1)
				atom_draw_polyline(surface, points, run, atom_widget_px(canvas, 2), color);
			for (size_t j = 0; j < run; j++)
				atom_draw_disc(surface, points[2*j], points[2*j+1], atom_widget_px(canvas, 2), color);
			run = 0;
			continue;
		}
		double down = curve->low == curve->high ? 0.5 :
			(curve->high - curve->values[i]) / (curve->high - curve->low);
		points[2*run] = area.x + inset + width * (i + 0.5) / FORECAST_HOURS;
		points[2*run+1] = area.y + inset + height * down;
		run++;
	}
}

static void show_hourly_curve(atom_widget *parent, const struct forecast_row *rows, size_t used,
	json_object *temperatures, gint64 now)
{
	page->curve = hourly_curve(rows, used, temperatures, now);
	if (!isfinite(page->curve.low))
		return;
	atom_widget *canvas = atom_canvas_add(parent, draw_temperature_curve, &page->curve);
	if (!canvas)
		return;
	atom_min_size(canvas, 0, 80);
	atom_expand(canvas, 1, 0);
	g_autofree char *low = temperature(page->curve.low);
	g_autofree char *high = temperature(page->curve.high);
	g_autofree char *range = g_strdup_printf("Temperature · Low %s · High %s", low, high);
	wrapped(parent, range);
}

static void hourly_forecast(atom_widget *parent, gint64 now)
{
	struct forecast_row rows[260];
	size_t used = hourly_rows(rows, now);
	json_object *hourly = key(data[FORECAST], "hourly");
	atom_style(atom_label_add(parent, "Next 48 hours"), "heading");
	if (!used)
		wrapped(parent, "Hourly forecast unavailable");
	else
		show_hourly_curve(parent, rows, used, key(hourly, "temperature_2m"), now);
	for (size_t i = 0; i < used; i++) {
		struct forecast_row *row = &rows[i];
		if (row->solar) {
			g_autofree char *text = g_strdup_printf("%.5s  %.5s · %s",
				row->time + 5, row->time + 11, row->solar == 1 ? "Sunrise" : "Sunset");
			wrapped(parent, text);
			continue;
		}
		size_t k = row->index;
		double code = number(at(key(hourly, "weather_code"), k));
		g_autofree char *temp = temperature(number(at(key(hourly, "temperature_2m"), k)));
		g_autofree char *rain = chance(number(at(key(hourly, "precipitation_probability"), k)));
		g_autofree char *amount = precipitation(number(at(key(hourly, "precipitation"), k)));
		g_autofree char *text = g_strdup_printf("%.5s  %.5s · %s · %s · %s · %s",
			row->time + 5, row->time + 11, condition(code, true).description, temp, rain, amount);
		wrapped(parent, text);
	}

}

static void daily_forecast(atom_widget *parent, gint64 now)
{
	g_autofree char *start = local_iso(now);
	atom_style(atom_label_add(parent, "10-day forecast"), "heading");
	bool any = false;
	for (size_t i = 0; i < count(key(key(data[FORECAST], "daily"), "time"), 10); i++) {
		const char *day = str(daily("time", i));
		if (strlen(day) != 10 || strncmp(day, start, 10) < 0) continue;
		any = true;
		g_autofree char *hi = temperature(number(daily("temperature_2m_max", i)));
		g_autofree char *lo = temperature(number(daily("temperature_2m_min", i)));
		g_autofree char *rain = chance(number(daily("precipitation_probability_max", i)));
		g_autofree char *text = g_strdup_printf("%s · %s · High %s · Low %s · %s",
			day, condition(number(daily("weather_code", i)), true).description, hi, lo, rain);
		wrapped(parent, text);
	}
	if (!any) wrapped(parent, "Daily forecast unavailable");
}

static const char *forecast_status(gint64 now)
{
	bool stale = false;
	for (int i = REPORT; i <= FORECAST; i++)
		stale |= timestamps[i] && now / 1000 - timestamps[i] > refresh_minutes * 120000LL;
	if (failed[REPORT] || failed[FORECAST])
		return data[REPORT] || data[FORECAST] ? "Update failed · Showing available data" : "Weather update failed";
	if (stale)
		return offline ? "Offline · Forecast may be outdated" : "Forecast may be outdated";
	if (offline) return "Offline forecast";
	return jobs[REPORT] || jobs[FORECAST] ? "Updating weather…" : "";
}

static void render_panel(void)
{
	if (!page) return;
	gint64 now = g_get_real_time();
	const char *status = forecast_status(now);
	atom_label_text_set(page->status, status);
	atom_visible_set(page->status, *status);
	atom_visible_set(page->map, place.pinned);
	atom_label_text_set(page->facts, summary);
	if (page->rows) atom_del(page->rows);
	atom_widget *scroll = atom_parent(page->facts);
	page->rows = atom_box_add(scroll, ATOM_VERTICAL);
	if (page->daily)
		daily_forecast(page->rows, now / G_USEC_PER_SEC);
	else
		hourly_forecast(page->rows, now / G_USEC_PER_SEC);
}

static void publish(void)
{
	struct conditions today = current();
	g_autofree char *location = place_label();
	g_autofree char *temp = temperature(today.temp);
	g_free(summary);
	summary = briefing(&today, location);
	g_free(today.description);
	g_free(label);
	g_free(tooltip);
	g_free(notice);
	label = g_strdup(today.night ? today.weather.night : today.weather.day);
	tooltip = g_strconcat(summary, "\n\nfred.weather v2.0.3", NULL);
	notice = isfinite(today.temp) ? g_strdup_printf("%s %s", location, temp) : g_strdup(location);
	if (changed_cb) changed_cb();
	render_panel();
}

static void cancel(enum request kind)
{
	if (jobs[kind]) {
		tam_exec_finish(jobs[kind]);
		jobs[kind] = NULL;
	}
}

static bool pump(void *unused)
{
	(void)unused;
	tam_loop_iterate(loop, 0);
	for (int i = 0; i < REQUEST_COUNT; i++)
		if (jobs[i]) return true;
	pump_timer = 0;
	return false;
}

static void finished(tam_exec_result_t *result, void *arg);

static bool start_job(enum request kind, const char *const args[], int ms, size_t cap)
{
	if (!loop || jobs[kind]) return false;
	GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
	const char *const base[] = {"/usr/bin/env", "-i", "PATH=/usr/bin:/bin", "LC_ALL=C"};
	for (size_t i = 0; i < G_N_ELEMENTS(base); i++) g_ptr_array_add(argv, g_strdup(base[i]));
	if (kind >= SAVE) {
		const char *const keys[] = {"HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME",
			"XDG_DATA_HOME", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS", "WAYLAND_DISPLAY",
			"DISPLAY", "XDG_CURRENT_DESKTOP"};
		for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
			const char *v = g_getenv(keys[i]);
			if (v && *v) g_ptr_array_add(argv, g_strdup_printf("%s=%s", keys[i], v));
		}
		const char *bin = g_getenv("TAMLINUX_BIN");
		g_autofree char *fallback = g_build_filename(g_get_home_dir(), ".local", "bin", NULL);
		if (!bin || !*bin) bin = fallback;
		if (g_path_is_absolute(bin)) {
			g_ptr_array_add(argv, g_strdup_printf("TAMLINUX_BIN=%s", bin));
			g_ptr_array_add(argv, g_strdup_printf("PATH=%s:/usr/bin:/bin", bin));
		}
	}
	for (size_t i = 0; args[i]; i++) g_ptr_array_add(argv, g_strdup(args[i]));
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = {.timeout_ms = ms, .max_output = cap};
	jobs[kind] = tam_exec_start(loop, (const char *const *)argv->pdata, &opts,
		finished, GINT_TO_POINTER(kind));
	g_ptr_array_unref(argv);
	if (!jobs[kind]) return false;
	if (!pump_timer) pump_timer = atom_loop_timer(atom_main_loop(), 50, pump, NULL);
	if (pump_timer <= 0) {
		cancel(kind);
		pump_timer = 0;
		return false;
	}
	return true;
}

static bool curl(enum request kind, const char *url, unsigned seconds, size_t cap)
{
	if (offline) return false;
	g_autofree char *max_time = g_strdup_printf("%u", seconds);
	g_autofree char *max_bytes = g_strdup_printf("%zu", cap);
	const char *args[] = {"/usr/bin/curl", "-q", "-gfsS", "--proto", "=https",
		"--connect-timeout", "5", "--max-time", max_time, "--max-filesize",
		max_bytes, "--", url, NULL};
	return start_job(kind, args, seconds * 1000 + 250, cap);
}

static char *helper(const char *command)
{
	const char *bin = g_getenv("TAMLINUX_BIN");
	if (bin && *bin) return g_path_is_absolute(bin) ? g_build_filename(bin, command, NULL) : NULL;
	return g_build_filename(g_get_home_dir(), ".local", "bin", command, NULL);
}

static void start_forecast(void)
{
	if (offline || jobs[FORECAST] || !due[FORECAST] || g_get_monotonic_time() < due[FORECAST])
		return;
	double lat = place.pinned ? place.lat : number(key(area(), "latitude"));
	double lon = place.pinned ? place.lon : number(key(area(), "longitude"));
	if (!coordinates(lat, lon)) return;
	g_autofree char *pin = coordinate_text(lat, lon);
	char *separator = strchr(pin, ',');
	*separator++ = '\0';
	g_autofree char *url = g_strdup_printf("https://api.open-meteo.com/v1/forecast"
		"?latitude=%s&longitude=%s"
		"&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,precipitation_sum,sunrise,sunset"
		"&hourly=temperature_2m,precipitation_probability,precipitation,weather_code,is_day"
		"&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,wind_direction_10m,weather_code,is_day"
		"&forecast_days=10&timezone=auto", pin, separator);
	if (curl(FORECAST, url, 5, FORECAST_LIMIT)) due[FORECAST] = 0;
	else due[FORECAST] = g_get_monotonic_time() + G_USEC_PER_SEC * 60;
}

static void tick(void)
{
	if (!enabled || offline) return;
	gint64 now = g_get_monotonic_time();
	if (!jobs[REPORT] && due[REPORT] && now >= due[REPORT]) {
		g_autofree char *url = g_strdup_printf("https://wttr.in/%s?format=j1", query);
		if (curl(REPORT, url, 10, REPORT_LIMIT)) due[REPORT] = 0;
		else due[REPORT] = now + G_USEC_PER_SEC * 60;
	}
	/* In automatic mode the fresh report resolves the location. */
	if (*query || !jobs[REPORT]) start_forecast();
}

void weather_refresh(void)
{
	if (!enabled || offline) return;
	for (int i = REPORT; i <= FORECAST; i++) {
		if (jobs[i]) continue;
		retries[i] = 0;
		due[i] = g_get_monotonic_time();
	}
	tick();
	render_panel();
}

static void reload_location(void)
{
	json_object *config = location_path ? read_json(AT_FDCWD, location_path, 4096, false) : NULL;
	g_autofree char *name = plain(str(key(config, "name")));
	double lat = number(key(config, "latitude")), lon = number(key(config, "longitude"));
	bool pinned = coordinates(lat, lon);
	json_object_put(config);
	g_autofree char *next = pinned ? coordinate_text(lat, lon) :
		g_uri_escape_string(name, "!'()*", false);
	bool location_changed = g_strcmp0(query, next) != 0;
	if (!location_changed && !g_strcmp0(name, place.name)) return;
	g_free(place.name);
	place = (struct location){g_steal_pointer(&name), lat, lon, pinned};
	if (location_changed) {
		g_free(query);
		query = g_steal_pointer(&next);
		for (int i = REPORT; i <= FORECAST; i++) {
			cancel(i);
			g_clear_pointer(&data[i], json_object_put);
			timestamps[i] = due[i] = 0;
			failed[i] = false;
		}
		load_cache(native_cache);
		if (!data[REPORT] && !data[FORECAST]) load_cache(stock_cache);
		weather_refresh();
	}
	publish();
}

static void request_finished(enum request kind, json_object *payload)
{
	bool ok = valid_payload(kind, payload);
	gint64 delay = refresh_minutes * 60LL;
	if (ok) {
		if (kind == REPORT && !*query && data[REPORT]) {
			json_object *new_area = at(key(payload, "nearest_area"), 0);
			double lat = number(key(new_area, "latitude")), lon = number(key(new_area, "longitude"));
			if (coordinates(lat, lon) && (lat != number(key(area(), "latitude")) ||
			    lon != number(key(area(), "longitude")))) {
				cancel(FORECAST);
				g_clear_pointer(&data[FORECAST], json_object_put);
				timestamps[FORECAST] = 0;
				due[FORECAST] = g_get_monotonic_time();
			}
		}
		json_object_put(data[kind]);
		data[kind] = json_object_get(payload);
		timestamps[kind] = g_get_real_time() / 1000;
		save_cache();
		retries[kind] = 0;
	} else if (retries[kind] < 3) {
		delay = 5LL << retries[kind]++;
	} else {
		retries[kind] = 0;
	}
	failed[kind] = !ok;
	due[kind] = g_get_monotonic_time() + delay * G_USEC_PER_SEC;
	tick();
	publish();
}

static atom_widget *button(atom_widget *parent, const char *text, atom_cb cb, void *arg)
{
	atom_widget *w = atom_button_add(parent, text);
	if (w && atom_on(w, ATOM_CLICKED, cb, arg) == 0) return w;
	atom_del(w);
	return NULL;
}

static bool zip_code(const char *text)
{
	size_t n = strlen(text);
	if (n != 5 && n != 10) return false;
	for (size_t i = 0; i < n; i++)
		if (i == 5 ? text[i] != '-' : !g_ascii_isdigit(text[i])) return false;
	return true;
}

static void reset_choices(void)
{
	for (size_t i = 0; i < G_N_ELEMENTS(choices); i++)
		g_clear_pointer(&choices[i].name, g_free);
	if (!page) return;
	atom_widget *parent = atom_parent(page->choices);
	atom_del(page->choices);
	page->choices = atom_box_add(parent, ATOM_VERTICAL);
	atom_box_padding_set(page->choices, 0);
}

static void save_choice(atom_widget *widget, void *arg)
{
	(void)widget;
	if (jobs[SAVE]) return;
	struct location *selected = arg;
	g_autofree char *command = helper("tam-weather-location");
	g_autofree char *pin = selected && selected->pinned ?
		coordinate_text(selected->lat, selected->lon) : NULL;
	const char *args[] = {command, selected ? "--set" : "--clear",
		selected ? selected->name : NULL, pin, NULL};
	bool pending = command && start_job(SAVE, args, 10000, 4096);
	atom_label_text_set(page->editor_status, pending ? "Saving location…" : "Could not save location");
}

static void result_choice(size_t n, const char *name, double lat, double lon)
{
	if (!*name || !coordinates(lat, lon)) return;
	choices[n] = (struct location){plain(name), lat, lon, true};
	button(page->choices, choices[n].name, save_choice, &choices[n]);
}

static void search_results(json_object *response)
{
	const char *input = atom_entry_text_get(page->entry);
	g_autofree char *text = g_strdup(input);
	bool zip = zip_code(g_strstrip(text));
	json_object *items = key(response, zip ? "places" : "results");
	size_t n = count(items, G_N_ELEMENTS(choices)), shown = 0;
	for (size_t i = 0; i < n; i++) {
		json_object *item = at(items, i);
		const char *name = str(key(item, zip ? "place name" : "name"));
		if (!*name) continue;
		const char *region = str(key(item, zip ? "state abbreviation" : "admin1"));
		g_autofree char *title = *region ? g_strdup_printf("%.*s, %.*s", 100, name, 100, region) :
			g_strdup(name);
		double lat = number(key(item, "latitude")), lon = number(key(item, "longitude"));
		if (!coordinates(lat, lon)) continue;
		result_choice(shown++, title, lat, lon);
	}
	atom_label_text_set(page->editor_status, shown ? "Choose a location" :
		response ? "No locations found" : "Location search failed");
}

static void finished(tam_exec_result_t *result, void *arg)
{
	enum request kind = GPOINTER_TO_INT(arg);
	bool ok = result->exit_code == 0 && !result->timed_out && !result->truncated;
	json_object *payload = ok && kind <= SEARCH ? parse(result->stdout_buf, result->stdout_len) : NULL;
	cancel(kind);
	if (kind <= FORECAST) request_finished(kind, payload);
	if (kind == SEARCH && page) search_results(payload);
	if (kind == SAVE) {
		if (ok) reload_location();
		if (page) {
			atom_label_text_set(page->editor_status, ok ? "Location saved" : "Could not save location");
			if (ok) reset_choices();
		}
	}
	json_object_put(payload);
}

static void search_changed(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	cancel(SEARCH);
	reset_choices();
	atom_label_text_set(page->editor_status, "");
}

static void search(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	search_changed(NULL, NULL);
	g_autofree char *query_text = plain(atom_entry_text_get(page->entry));
	if (strlen(query_text) < 2) {
		atom_label_text_set(page->editor_status, "Enter a city, US ZIP code, or coordinates");
		return;
	}
	g_auto(GStrv) parts = g_strsplit(query_text, ",", 3);
	if (parts[1] && !parts[2]) {
		char *lat_end, *lon_end;
		char *a = g_strstrip(parts[0]), *b = g_strstrip(parts[1]);
		double lat = g_ascii_strtod(a, &lat_end), lon = g_ascii_strtod(b, &lon_end);
		if (lat_end != a && lon_end != b && !*lat_end && !*lon_end && coordinates(lat, lon)) {
			result_choice(0, "Pinned location", lat, lon);
			atom_label_text_set(page->editor_status, "Choose Pinned location to save these coordinates");
			return;
		}
	}
	g_autofree char *encoded = g_uri_escape_string(query_text, NULL, false);
	g_autofree char *url = zip_code(query_text) ?
		g_strdup_printf("https://api.zippopotam.us/us/%.5s", query_text) :
		g_strdup_printf("https://geocoding-api.open-meteo.com/v1/search?name=%s&count=5&language=en&format=json", encoded);
	bool pending = curl(SEARCH, url, 5, SEARCH_LIMIT);
	atom_label_text_set(page->editor_status, pending ? "Searching…" :
		offline ? "Location search is offline" : "Location search failed");
}

static void hide_editor(atom_widget *widget, void *arg);

static void show_editor(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	if (!page->editing) {
		page->editing = true;
		atom_visible_set(page->editor, true);
	}
	atom_focus(page->entry);
}

static void hide_editor(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	search_changed(NULL, NULL);
	page->editing = false;
	atom_visible_set(page->editor, false);
	atom_focus(page->edit);
}

static void map_location(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	if (!place.pinned) return;
	g_autofree char *pin = coordinate_text(place.lat, place.lon);
	char *lon = strchr(pin, ',');
	*lon++ = '\0';
	g_autofree char *url = g_strdup_printf("https://www.openstreetmap.org/?mlat=%s&mlon=%s#map=15/%s/%s",
		pin, lon, pin, lon);
	const char *args[] = {"/usr/bin/xdg-open", url, NULL};
	start_job(MAP, args, 15000, 4096);
}

void weather_notify(void)
{
	g_autofree char *command = helper("tam-notification-send");
	g_autofree char *headline = notice && *notice == '-' ?
		g_strconcat("Weather · ", notice, NULL) : NULL;
	const char *args[] = {command, headline ? headline : notice, NULL};
	if (command && notice) start_job(NOTICE, args, 15000, 4096);
}

static void refresh_button(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	weather_refresh();
}

static void notice_button(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	weather_notify();
}

static void forecast_period(atom_widget *widget, void *arg)
{
	(void)widget;
	page->daily = GPOINTER_TO_INT(arg);
	render_panel();
	atom_scroller_region_show(atom_parent(atom_parent(page->rows)), 0, 0, 1, 1);
}

static void panel_destroyed(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	g_clear_pointer(&page, g_free);
	cancel(SEARCH);
	reset_choices();
}

bool weather_panel(atom_widget *parent)
{
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root || atom_on(root, ATOM_DESTROY, panel_destroyed, NULL) != 0) {
		atom_del(root);
		return false;
	}
	page = g_new0(struct panel, 1);
	atom_expand(root, 1, 1);
	atom_widget *actions = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(actions, 0);
	page->edit = button(actions, "Location", show_editor, NULL);
	button(actions, "Refresh", refresh_button, NULL);
	button(actions, "Notify", notice_button, NULL);
	page->map = button(actions, "Map", map_location, NULL);
	page->editor = atom_box_add(root, ATOM_VERTICAL);
	atom_box_padding_set(page->editor, 0);
	page->entry = atom_entry_add(page->editor);
	page->editor_status = atom_label_add(page->editor, "");
	atom_label_wrap_set(page->editor_status, true);
	page->choices = atom_box_add(page->editor, ATOM_VERTICAL);
	atom_widget *edit_actions = atom_box_add(page->editor, ATOM_HORIZONTAL);
	atom_box_padding_set(edit_actions, 0);
	button(edit_actions, "Search", search, NULL);
	button(edit_actions, "Auto-detect", save_choice, NULL);
	button(edit_actions, "Cancel", hide_editor, NULL);
	atom_entry_placeholder_set(page->entry, "City, US ZIP, or latitude, longitude");
	atom_on(page->entry, ATOM_CHANGED, search_changed, NULL);
	atom_on(page->entry, ATOM_ACTIVATED, search, NULL);
	atom_visible_set(page->editor, false);
	atom_scope_key(page->editor, 0, ATOM_KEY_ESC, hide_editor, NULL);
	atom_widget *period = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(period, 0);
	button(period, "Hourly", forecast_period, NULL);
	button(period, "Daily", forecast_period, GINT_TO_POINTER(1));
	atom_widget *scroller = atom_scroller_add(root);
	atom_expand(scroller, 1, 1);
	atom_scroller_keyboard_set(scroller, true);
	atom_widget *content = atom_box_add(scroller, ATOM_VERTICAL);
	page->facts = atom_label_add(content, "");
	atom_label_wrap_set(page->facts, true);
	page->status = atom_label_add(content, "");
	atom_label_wrap_set(page->status, true);
	publish();
	atom_focus(page->edit);
	return true;
}

bool weather_area(const char **name, const char **region, double *lat, double *lon)
{
	json_object *nearest = area();
	if (!nearest) return false;
	*name = area_text("areaName");
	*region = area_text("region");
	*lat = number(key(nearest, "latitude"));
	*lon = number(key(nearest, "longitude"));
	return true;
}

const char *weather_label(void) { return label ? label : "\uf185"; }
const char *weather_tooltip(void) { return tooltip ? tooltip : "Weather"; }

void weather_update(json_object *settings, bool active)
{
	g_autofree char *raw_unit = g_strdup(str(key(settings, "unit")));
	const char *value = g_strstrip(raw_unit);
	int setting = !g_ascii_strcasecmp(value, "imperial") ? 1 :
		!g_ascii_strcasecmp(value, "metric") ? -1 : 0;
	double interval = number(key(settings, "refreshMinutes"));
	int minutes = isfinite(interval) && interval != 0 ? (int)CLAMP(interval, 1, 1440) : 15;
	bool changed = setting != unit || minutes != refresh_minutes;
	bool newly_enabled = active && !enabled;
	if (!active && enabled)
		for (int i = REPORT; i <= FORECAST; i++) cancel(i);
	enabled = active;
	unit = setting;
	refresh_minutes = minutes;
	if (!enabled) return;
	reload_location();
	if (newly_enabled || changed) weather_refresh();
	tick();
	gint64 minute = g_get_real_time() / (60 * G_USEC_PER_SEC);
	if (changed || display_minute != minute) {
		display_minute = minute;
		publish();
	}
}

void weather_start(void (*changed)(void))
{
	changed_cb = changed;
	loop = tam_loop_new();
	offline = !g_strcmp0(g_getenv("TAMLINUX_WEATHER_OFFLINE"), "1");
	location_path = tam_xdg_path(TAM_XDG_STATE, "settings", "weather.json", false);
	stock_cache = tam_xdg_path(TAM_XDG_CACHE, "weather", NULL, false);
	g_autofree char *base = tam_xdg_base(TAM_XDG_CACHE);
	if (base) native_cache = g_build_filename(base, WEATHER_ID, NULL);
	publish();
}

void weather_stop(void)
{
	for (int i = 0; i < REQUEST_COUNT; i++) cancel(i);
	if (pump_timer) {
		atom_loop_timer_cancel(atom_main_loop(), pump_timer);
		pump_timer = 0;
	}
	g_clear_pointer(&loop, tam_loop_free);
	for (int i = REPORT; i <= FORECAST; i++)
		g_clear_pointer(&data[i], json_object_put);
	for (size_t i = 0; i < G_N_ELEMENTS(choices); i++)
		g_clear_pointer(&choices[i].name, g_free);
	g_clear_pointer(&query, g_free);
	g_clear_pointer(&place.name, g_free);
	g_clear_pointer(&location_path, g_free);
	g_clear_pointer(&native_cache, g_free);
	g_clear_pointer(&stock_cache, g_free);
	g_clear_pointer(&label, g_free);
	g_clear_pointer(&summary, g_free);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&notice, g_free);
}

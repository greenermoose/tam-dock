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

enum { FORECAST_HOURS = 48, MAX_HOURLY_ITEMS = 64, MAX_DAILY_ITEMS = 10 };
struct temperature_curve {
	double values[FORECAST_HOURS];
	double low, high;
};

struct hourly_item {
	char time_label[12];
	char date_label[8];
	const char *icon;
	char temp_label[16];
	double temp_val;
	bool is_solar;
	int rain_pct;
	char rain_amt[16];
};

struct daily_item {
	char day_label[16];
	const char *icon;
	char desc[40];
	int rain_pct;
	char low_label[12];
	char high_label[12];
	bool is_today;
};

struct hero_data {
	const char *icon;
	char temp_num[16];
	char temp_unit[8];
	char desc[48];
	char hi_lo[32];
	char feels[24];
	char wind[32];
	char humidity[16];
	char rain[16];
	bool valid;
};

enum wx_pending {
	WX_PEND_NONE,
	WX_PEND_LOC,
	WX_PEND_MAP,
	WX_PEND_REFRESH,
	WX_PEND_CLOSE,
	WX_PEND_PREV,
	WX_PEND_NEXT
};

struct panel {
	struct temperature_curve curve;
	struct hero_data hero;
	struct hourly_item hourly[MAX_HOURLY_ITEMS];
	size_t hourly_count;
	double hourly_low, hourly_high;
	struct daily_item daily[MAX_DAILY_ITEMS];
	size_t daily_count;
	double scroll_x, max_scroll;
	bool dragging;
	int drag_start_x;
	double drag_start_scroll;
	bool editing;
	enum wx_pending pending;
	void (*close_cb)(void);
	atom_widget *root, *status, *loc_btn, *map_btn;
	atom_widget *editor, *entry, *choices, *editor_status;
	atom_widget *hero_canvas, *hourly_canvas, *daily_canvas;
	atom_widget *hourly_prev, *hourly_next;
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

static const char *wmo_description(double code)
{
	if (!isfinite(code))
		return "Cloudy";
	switch ((int)code) {
	case 0: return "Clear Sky";
	case 1: return "Mainly Clear";
	case 2: return "Partly Cloudy";
	case 3: return "Overcast";
	case 45: return "Fog";
	case 48: return "Freezing Fog";
	case 51: return "Light Drizzle";
	case 53: return "Moderate Drizzle";
	case 55: return "Dense Drizzle";
	case 56: return "Light Freezing Drizzle";
	case 57: return "Dense Freezing Drizzle";
	case 61: return "Slight Rain";
	case 63: return "Moderate Rain";
	case 65: return "Heavy Rain";
	case 66: return "Light Freezing Rain";
	case 67: return "Heavy Freezing Rain";
	case 71: return "Slight Snow";
	case 73: return "Moderate Snow";
	case 75: return "Heavy Snow";
	case 77: return "Snow Grains";
	case 80: return "Slight Showers";
	case 81: return "Moderate Showers";
	case 82: return "Violent Showers";
	case 85: return "Slight Snow Showers";
	case 86: return "Heavy Snow Showers";
	case 95: return "Thunderstorm";
	case 96: return "Thunderstorm w/ Hail";
	case 99: return "Severe Thunderstorm";
	default: return "Cloudy";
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

G_GNUC_UNUSED static struct temperature_curve hourly_curve(const struct forecast_row *rows, size_t used,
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

static atom_color wx_alpha(atom_color c, uint8_t a)
{
	return ((atom_color)a << 24) | (c & 0x00ffffffu);
}

static void format_12h(const char *iso, bool with_min, char *out, size_t n)
{
	if (!iso || strlen(iso) < 16) {
		g_strlcpy(out, "", n);
		return;
	}
	int h = atoi(iso + 11);
	int m = atoi(iso + 14);
	const char *ap = h >= 12 ? "PM" : "AM";
	int h12 = h % 12;
	if (h12 == 0)
		h12 = 12;
	if (with_min)
		g_snprintf(out, n, "%d:%02d %s", h12, m, ap);
	else
		g_snprintf(out, n, "%d %s", h12, ap);
}

static void format_day_label(const char *iso, bool is_today, char *out, size_t n)
{
	if (is_today) {
		g_strlcpy(out, "Today", n);
		return;
	}
	if (!iso || strlen(iso) < 10) {
		g_strlcpy(out, iso ? iso : "", n);
		return;
	}
	int y = atoi(iso), m = atoi(iso + 5), d = atoi(iso + 8);
	g_autoptr(GDateTime) dt = g_date_time_new_utc(y, m, d, 12, 0, 0);
	if (!dt) {
		g_strlcpy(out, iso, n);
		return;
	}
	static const char *const wdays[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
	static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	int wd = g_date_time_get_day_of_week(dt);
	g_snprintf(out, n, "%s %s %d",
		wd >= 1 && wd <= 7 ? wdays[wd - 1] : "",
		m >= 1 && m <= 12 ? months[m - 1] : "", d);
}

static void draw_droplet(struct atom_surface *s, float cx, float cy, float sc, atom_color col)
{
	float r = 2.6f * sc;
	atom_draw_disc(s, cx, cy + 1.0f * sc, r, col);
	float tri[6] = {
		cx, cy - 3.6f * sc,
		cx - r * 0.92f, cy + 0.6f * sc,
		cx + r * 0.92f, cy + 0.6f * sc
	};
	atom_draw_polygon(s, tri, 3, col);
}

static void draw_thermo(struct atom_surface *s, float cx, float cy, float sc, atom_color col)
{
	float stem[4] = { cx, cy - 4.2f * sc, cx, cy + 1.8f * sc };
	atom_draw_polyline(s, stem, 2, 1.8f * sc, col);
	atom_draw_disc(s, cx, cy + 2.4f * sc, 2.3f * sc, col);
}

static void draw_wind_icon(struct atom_surface *s, float cx, float cy, float sc, atom_color col)
{
	float l1[4] = { cx - 4.5f * sc, cy - 2.2f * sc, cx + 3.5f * sc, cy - 2.2f * sc };
	float l2[4] = { cx - 4.5f * sc, cy + 0.4f * sc, cx + 4.8f * sc, cy + 0.4f * sc };
	float l3[4] = { cx - 3.0f * sc, cy + 3.0f * sc, cx + 2.5f * sc, cy + 3.0f * sc };
	float w = 1.4f * sc;
	atom_draw_polyline(s, l1, 2, w, col);
	atom_draw_polyline(s, l2, 2, w, col);
	atom_draw_polyline(s, l3, 2, w, col);
}

static void draw_hero_card(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	if (!page)
		return;
	const struct hero_data *h = &page->hero;
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_color blue = ATOM_RGB(0x5b, 0x9b, 0xf8);
	int rad = atom_widget_px(canvas, 8);
	int bw = atom_widget_px(canvas, 1);
	if (bw < 1) bw = 1;

	atom_draw_rrect(s, area, rad, wx_alpha(fg, 14));
	atom_draw_rrect_border(s, area, rad, bw, wx_alpha(fg, 36));

	if (!h->valid) {
		struct atom_font *fm = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
		if (fm) {
			const char *msg = "Current conditions unavailable";
			int tw = atom_text_width(fm, msg, strlen(msg));
			int tx = area.x + (area.w - tw) / 2;
			int ty = area.y + (area.h - fm->line_h) / 2 + fm->ascent;
			atom_text_draw_fit(s, fm, tx, ty, msg, strlen(msg), area.w - 16, wx_alpha(fg, 140));
		}
		return;
	}

	float sc = (float)atom_widget_px(canvas, 100) / 100.0f;
	if (sc < 1.0f) sc = 1.0f;
	int pad_x = atom_widget_px(canvas, 18);

	/* Left: large weather icon */
	struct atom_font *f_icon = atom_widget_font(canvas, ATOM_FONT_SANS, 34);
	int icon_w = atom_widget_px(canvas, 50);
	if (f_icon && h->icon && *h->icon) {
		int iw = atom_text_width(f_icon, h->icon, strlen(h->icon));
		int ix = area.x + pad_x + (icon_w - iw) / 2;
		int iy = area.y + (area.h - f_icon->line_h) / 2 + f_icon->ascent;
		atom_text_draw_fit(s, f_icon, ix, iy, h->icon, strlen(h->icon), icon_w + 16, accent);
	}

	/* Middle-left: big temperature + description + H/L */
	int tx = area.x + pad_x + icon_w + atom_widget_px(canvas, 14);
	struct atom_font *f_big = atom_widget_font(canvas, ATOM_FONT_SANS, 26);
	struct atom_font *f_unit = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *f_desc = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *f_sub = atom_widget_font(canvas, ATOM_FONT_SANS, 10);

	int top_y = area.y + atom_widget_px(canvas, 16);
	if (f_big) {
		int nw = atom_text_width(f_big, h->temp_num, strlen(h->temp_num));
		atom_text_draw_fit(s, f_big, tx, top_y + f_big->ascent,
			h->temp_num, strlen(h->temp_num), 120, wx_alpha(fg, 245));
		if (f_unit) {
			atom_text_draw_fit(s, f_unit, tx + nw + atom_widget_px(canvas, 2),
				top_y + f_unit->ascent + atom_widget_px(canvas, 2),
				h->temp_unit, strlen(h->temp_unit), 40, wx_alpha(fg, 165));
		}
		top_y += f_big->line_h + atom_widget_px(canvas, 2);
	}
	if (f_desc && h->desc[0]) {
		atom_text_draw_fit(s, f_desc, tx, top_y + f_desc->ascent,
			h->desc, strlen(h->desc), 160, wx_alpha(fg, 225));
		top_y += f_desc->line_h + atom_widget_px(canvas, 2);
	}
	if (f_sub && h->hi_lo[0]) {
		atom_text_draw_fit(s, f_sub, tx, top_y + f_sub->ascent,
			h->hi_lo, strlen(h->hi_lo), 160, wx_alpha(fg, 130));
	}

	/* Right side: 2x2 metrics grid (Feels, Wind / Humidity, Rain) */
	struct atom_font *f_met = atom_widget_font(canvas, ATOM_FONT_SANS, 11);
	if (f_met) {
		int col1_x = area.x + (int)(area.w * 0.54);
		int col2_x = area.x + (int)(area.w * 0.77);
		int row1_y = area.y + atom_widget_px(canvas, 34);
		int row2_y = area.y + atom_widget_px(canvas, 60);
		int icon_off = atom_widget_px(canvas, 12);
		atom_color mc = wx_alpha(fg, 210);

		draw_thermo(s, (float)col1_x, (float)(row1_y + f_met->line_h / 2), sc, blue);
		atom_text_draw_fit(s, f_met, col1_x + icon_off, row1_y + f_met->ascent,
			h->feels, strlen(h->feels), col2_x - col1_x - icon_off - 4, mc);

		draw_wind_icon(s, (float)col2_x, (float)(row1_y + f_met->line_h / 2), sc, wx_alpha(fg, 160));
		atom_text_draw_fit(s, f_met, col2_x + icon_off, row1_y + f_met->ascent,
			h->wind, strlen(h->wind), area.x + area.w - col2_x - icon_off - 8, mc);

		draw_droplet(s, (float)col1_x, (float)(row2_y + f_met->line_h / 2), sc, blue);
		atom_text_draw_fit(s, f_met, col1_x + icon_off, row2_y + f_met->ascent,
			h->humidity, strlen(h->humidity), col2_x - col1_x - icon_off - 4, mc);

		draw_droplet(s, (float)col2_x, (float)(row2_y + f_met->line_h / 2), sc, blue);
		atom_text_draw_fit(s, f_met, col2_x + icon_off, row2_y + f_met->ascent,
			h->rain, strlen(h->rain), area.x + area.w - col2_x - icon_off - 8, mc);
	}
}

static void draw_hourly_strip(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	if (!page)
		return;
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color blue = ATOM_RGB(0x5b, 0x9b, 0xf8);
	float sc = (float)atom_widget_px(canvas, 100) / 100.0f;
	if (sc < 1.0f) sc = 1.0f;

	if (page->hourly_count == 0) {
		struct atom_font *fm = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
		if (fm) {
			const char *msg = "Hourly forecast unavailable";
			int tw = atom_text_width(fm, msg, strlen(msg));
			atom_text_draw_fit(s, fm, area.x + (area.w - tw) / 2,
				area.y + (area.h - fm->line_h) / 2 + fm->ascent,
				msg, strlen(msg), area.w, wx_alpha(fg, 130));
		}
		return;
	}

	double col_w = atom_widget_px(canvas, 74);
	double total_w = col_w * (double)page->hourly_count;
	double max_sc = total_w - area.w;
	if (max_sc < 0) max_sc = 0;
	page->max_scroll = max_sc;
	if (page->scroll_x > max_sc) page->scroll_x = max_sc;
	if (page->scroll_x < 0) page->scroll_x = 0;

	struct atom_font *f_time = atom_widget_font(canvas, ATOM_FONT_SANS, 11);
	struct atom_font *f_date = atom_widget_font(canvas, ATOM_FONT_SANS, 9);
	struct atom_font *f_icon = atom_widget_font(canvas, ATOM_FONT_SANS, 18);
	struct atom_font *f_temp = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *f_rain = atom_widget_font(canvas, ATOM_FONT_SANS, 10);

	int y_time = area.y + atom_widget_px(canvas, 4);
	int y_date = area.y + atom_widget_px(canvas, 21);
	int y_icon = area.y + atom_widget_px(canvas, 38);
	int y_temp = area.y + atom_widget_px(canvas, 68);
	int curve_top = area.y + atom_widget_px(canvas, 96);
	int curve_h = atom_widget_px(canvas, 34);
	int y_rain = area.y + atom_widget_px(canvas, 144);
	int y_amt = area.y + atom_widget_px(canvas, 164);

	/* Collect visible temperature curve points */
	float pts[MAX_HOURLY_ITEMS * 2];
	size_t npts = 0;
	double span = page->hourly_high - page->hourly_low;

	for (size_t i = 0; i < page->hourly_count; i++) {
		const struct hourly_item *it = &page->hourly[i];
		double cx_f = area.x + (i + 0.5) * col_w - page->scroll_x;
		int cx = (int)lround(cx_f);

		if (!it->is_solar && isfinite(it->temp_val)) {
			double frac = span > 0.01 ? (page->hourly_high - it->temp_val) / span : 0.5;
			pts[npts * 2] = (float)cx_f;
			pts[npts * 2 + 1] = (float)(curve_top + frac * curve_h);
			npts++;
		}

		if (cx + col_w < area.x || cx - col_w > area.x + area.w)
			continue;

		if (f_time && it->time_label[0]) {
			int tw = atom_text_width(f_time, it->time_label, strlen(it->time_label));
			atom_text_draw_fit(s, f_time, cx - tw / 2, y_time + f_time->ascent,
				it->time_label, strlen(it->time_label), (int)col_w, wx_alpha(fg, 200));
		}
		if (f_date && it->date_label[0]) {
			int dw = atom_text_width(f_date, it->date_label, strlen(it->date_label));
			atom_text_draw_fit(s, f_date, cx - dw / 2, y_date + f_date->ascent,
				it->date_label, strlen(it->date_label), (int)col_w, wx_alpha(fg, 110));
		}
		if (f_icon && it->icon && *it->icon) {
			int iw = atom_text_width(f_icon, it->icon, strlen(it->icon));
			atom_text_draw_fit(s, f_icon, cx - iw / 2, y_icon + f_icon->ascent,
				it->icon, strlen(it->icon), (int)col_w, wx_alpha(fg, 220));
		}
		if (f_temp && it->temp_label[0]) {
			int tw = atom_text_width(f_temp, it->temp_label, strlen(it->temp_label));
			atom_color tc = it->is_solar ? wx_alpha(fg, 180) : wx_alpha(fg, 240);
			atom_text_draw_fit(s, f_temp, cx - tw / 2, y_temp + f_temp->ascent,
				it->temp_label, strlen(it->temp_label), (int)col_w, tc);
		}
		if (!it->is_solar && f_rain) {
			char pbuf[12];
			g_snprintf(pbuf, sizeof(pbuf), "%d%%", it->rain_pct);
			int pw = atom_text_width(f_rain, pbuf, strlen(pbuf));
			int drop_gap = atom_widget_px(canvas, 8);
			int tot = drop_gap + pw;
			int sx = cx - tot / 2;
			atom_color dc = it->rain_pct >= 30 ? blue :
				it->rain_pct > 0 ? wx_alpha(fg, 210) : wx_alpha(fg, 120);
			draw_droplet(s, (float)(sx + atom_widget_px(canvas, 2)),
				(float)(y_rain + f_rain->line_h / 2), sc * 0.85f, dc);
			atom_text_draw_fit(s, f_rain, sx + drop_gap, y_rain + f_rain->ascent,
				pbuf, strlen(pbuf), (int)col_w,
				it->rain_pct >= 30 ? blue : wx_alpha(fg, it->rain_pct > 0 ? 220 : 140));
			if (f_date && it->rain_amt[0]) {
				int aw = atom_text_width(f_date, it->rain_amt, strlen(it->rain_amt));
				atom_text_draw_fit(s, f_date, cx - aw / 2, y_amt + f_date->ascent,
					it->rain_amt, strlen(it->rain_amt), (int)col_w, wx_alpha(fg, 110));
			}
		}
	}

	if (npts > 1) {
		atom_color line_c = wx_alpha(fg, 180);
		atom_draw_polyline(s, pts, npts, 1.8f * sc, line_c);
		for (size_t j = 0; j < npts; j++)
			atom_draw_disc(s, pts[j * 2], pts[j * 2 + 1], 2.8f * sc, wx_alpha(fg, 220));
	}
}

static void run_wx_pending(void *unused);

static bool input_hourly_strip(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	(void)data;
	if (!page)
		return false;

	if (in->type == ATOM_CANVAS_PRESS && in->button == ATOM_POINTER_LEFT) {
		page->dragging = true;
		page->drag_start_x = in->x;
		page->drag_start_scroll = page->scroll_x;
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_GRABBING);
		return true;
	}
	if (in->type == ATOM_CANVAS_RELEASE) {
		if (page->dragging) {
			page->dragging = false;
			atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_GRAB);
			return true;
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_MOTION) {
		if (page->dragging) {
			double next = page->drag_start_scroll - (in->x - page->drag_start_x);
			if (next < 0) next = 0;
			if (next > page->max_scroll) next = page->max_scroll;
			if (next != page->scroll_x) {
				page->scroll_x = next;
				atom_canvas_redraw(canvas);
			}
			return true;
		}
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_GRAB);
		return false;
	}
	if (in->type == ATOM_CANVAS_LEAVE) {
		page->dragging = false;
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_DEFAULT);
		return false;
	}
	if (in->type == ATOM_CANVAS_SCROLL) {
		double next = page->scroll_x + in->delta * 1.5;
		if (next < 0) next = 0;
		if (next > page->max_scroll) next = page->max_scroll;
		if (next != page->scroll_x) {
			page->scroll_x = next;
			atom_canvas_redraw(canvas);
			return true;
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_KEY) {
		if (in->key == ATOM_KEY_ENTER && page->pending == WX_PEND_NONE) {
			page->pending = WX_PEND_LOC;
			atom_loop_defer(atom_main_loop(), run_wx_pending, NULL);
			return true;
		}
		double step = atom_widget_px(canvas, 74) * 3;
		if (in->key == ATOM_KEY_LEFT || in->key == ATOM_KEY_RIGHT) {
			double next = page->scroll_x + (in->key == ATOM_KEY_RIGHT ? step : -step);
			if (next < 0) next = 0;
			if (next > page->max_scroll) next = page->max_scroll;
			if (next != page->scroll_x) {
				page->scroll_x = next;
				atom_canvas_redraw(canvas);
			}
			return true;
		}
	}
	return false;
}

static void draw_daily_outlook(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	if (!page)
		return;
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color blue = ATOM_RGB(0x5b, 0x9b, 0xf8);
	float sc = (float)atom_widget_px(canvas, 100) / 100.0f;
	if (sc < 1.0f) sc = 1.0f;

	if (page->daily_count == 0) {
		struct atom_font *fm = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
		if (fm) {
			const char *msg = "Daily forecast unavailable";
			int tw = atom_text_width(fm, msg, strlen(msg));
			atom_text_draw_fit(s, fm, area.x + (area.w - tw) / 2,
				area.y + (area.h - fm->line_h) / 2 + fm->ascent,
				msg, strlen(msg), area.w, wx_alpha(fg, 130));
		}
		return;
	}

	struct atom_font *f_txt = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *f_ico = atom_widget_font(canvas, ATOM_FONT_SANS, 15);
	struct atom_font *f_pct = atom_widget_font(canvas, ATOM_FONT_SANS, 11);
	int row_h = atom_widget_px(canvas, 34);
	int pad_x = atom_widget_px(canvas, 6);
	int x_day = area.x + pad_x;
	int x_ico = area.x + (int)(area.w * 0.22);
	int x_desc = area.x + (int)(area.w * 0.28);
	int x_rain = area.x + (int)(area.w * 0.56);
	int x_right = area.x + area.w - pad_x;

	for (size_t i = 0; i < page->daily_count; i++) {
		const struct daily_item *d = &page->daily[i];
		int ry = area.y + (int)i * row_h;

		if (f_txt) {
			int ty = ry + (row_h - f_txt->line_h) / 2 + f_txt->ascent;
			atom_text_draw_fit(s, f_txt, x_day, ty,
				d->day_label, strlen(d->day_label), x_ico - x_day - 6,
				d->is_today ? wx_alpha(fg, 245) : wx_alpha(fg, 195));
			atom_text_draw_fit(s, f_txt, x_desc, ty,
				d->desc, strlen(d->desc), x_rain - x_desc - 8,
				wx_alpha(fg, 190));

			/* Right-aligned Low - High */
			int hw = atom_text_width(f_txt, d->high_label, strlen(d->high_label));
			int dash_w = atom_text_width(f_txt, " – ", strlen(" – "));
			int lw = atom_text_width(f_txt, d->low_label, strlen(d->low_label));
			int hx = x_right - hw;
			int dx = hx - dash_w;
			int lx = dx - lw;
			atom_text_draw_fit(s, f_txt, lx, ty, d->low_label, strlen(d->low_label), lw + 4, wx_alpha(fg, 130));
			atom_text_draw_fit(s, f_txt, dx, ty, " – ", strlen(" – "), dash_w + 4, wx_alpha(fg, 100));
			atom_text_draw_fit(s, f_txt, hx, ty, d->high_label, strlen(d->high_label), hw + 4, wx_alpha(fg, 240));
		}
		if (f_ico && d->icon && *d->icon) {
			int iy = ry + (row_h - f_ico->line_h) / 2 + f_ico->ascent;
			atom_text_draw_fit(s, f_ico, x_ico, iy, d->icon, strlen(d->icon), 28, wx_alpha(fg, 190));
		}
		if (f_pct) {
			char pbuf[12];
			g_snprintf(pbuf, sizeof(pbuf), "%d%%", d->rain_pct);
			int py = ry + (row_h - f_pct->line_h) / 2 + f_pct->ascent;
			atom_color dc = d->rain_pct >= 30 ? blue :
				d->rain_pct > 0 ? wx_alpha(fg, 210) : wx_alpha(fg, 100);
			draw_droplet(s, (float)(x_rain + atom_widget_px(canvas, 3)),
				(float)(ry + row_h / 2), sc * 0.85f, dc);
			atom_text_draw_fit(s, f_pct, x_rain + atom_widget_px(canvas, 12), py,
				pbuf, strlen(pbuf), 48,
				d->rain_pct >= 30 ? blue : wx_alpha(fg, d->rain_pct > 0 ? 220 : 110));
		}
	}
}

enum wx_icon_kind { WX_ICO_MAP, WX_ICO_REFRESH, WX_ICO_CLOSE, WX_ICO_PREV, WX_ICO_NEXT };

struct wx_icon_btn {
	enum wx_icon_kind kind;
	enum wx_pending action;
	bool hovered;
};

static void free_wx_icon(atom_widget *w, void *data)
{
	(void)w;
	g_free(data);
}

static void draw_wx_icon(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct wx_icon_btn *b = data;
	atom_color fg = atom_widget_color(canvas, "fg");
	if (b->hovered)
		atom_draw_rrect(s, area, atom_widget_px(canvas, 6), wx_alpha(fg, 26));

	float cx = area.x + area.w * 0.5f;
	float cy = area.y + area.h * 0.5f;
	float sc = (float)atom_widget_px(canvas, 100) / 100.0f;
	if (sc < 1.0f) sc = 1.0f;
	atom_color ic = b->hovered ? fg : wx_alpha(fg, 200);

	if (b->kind == WX_ICO_CLOSE) {
		float r = 5.0f * sc, w = 2.0f * sc;
		float d1[4] = { cx - r, cy - r, cx + r, cy + r };
		float d2[4] = { cx + r, cy - r, cx - r, cy + r };
		atom_draw_polyline(s, d1, 2, w, ic);
		atom_draw_polyline(s, d2, 2, w, ic);
		float cap = w * 0.48f;
		atom_draw_disc(s, cx - r, cy - r, cap, ic);
		atom_draw_disc(s, cx + r, cy + r, cap, ic);
		atom_draw_disc(s, cx + r, cy - r, cap, ic);
		atom_draw_disc(s, cx - r, cy + r, cap, ic);
	} else if (b->kind == WX_ICO_REFRESH) {
		const float pi = 3.14159265f;
		float r = 5.6f * sc, w = 1.7f * sc;
		float pts[42];
		for (int i = 0; i <= 20; i++) {
			float a = -0.35f * pi + (1.65f * pi * i) / 20.0f;
			pts[i * 2] = cx + cosf(a) * r;
			pts[i * 2 + 1] = cy + sinf(a) * r;
		}
		atom_draw_polyline(s, pts, 21, w, ic);
		float ax = pts[0], ay = pts[1];
		float head[6] = { ax - 3.6f * sc, ay - 0.6f * sc, ax + 0.6f * sc, ay + 0.6f * sc,
			ax - 0.2f * sc, ay - 3.8f * sc };
		atom_draw_polyline(s, head, 3, w, ic);
	} else if (b->kind == WX_ICO_MAP) {
		float w = 1.5f * sc;
		float x0 = cx - 6.0f * sc, x1 = cx - 2.0f * sc, x2 = cx + 2.0f * sc, x3 = cx + 6.0f * sc;
		float yt = cy - 5.0f * sc, yb = cy + 5.0f * sc, off = 1.4f * sc;
		float outline[14] = {
			x0, yt + off, x1, yt, x2, yt + off, x3, yt,
			x3, yb - off, x2, yb, x1, yb - off
		};
		float close_l[6] = { x1, yb - off, x0, yb, x0, yt + off };
		float fold1[4] = { x1, yt, x1, yb - off };
		float fold2[4] = { x2, yt + off, x2, yb };
		atom_draw_polyline(s, outline, 7, w, ic);
		atom_draw_polyline(s, close_l, 3, w, ic);
		atom_draw_polyline(s, fold1, 2, w, ic);
		atom_draw_polyline(s, fold2, 2, w, ic);
	} else if (b->kind == WX_ICO_PREV || b->kind == WX_ICO_NEXT) {
		float dir = b->kind == WX_ICO_NEXT ? 1.0f : -1.0f;
		float pts[6] = {
			cx - dir * 2.5f * sc, cy - 4.2f * sc,
			cx + dir * 2.2f * sc, cy,
			cx - dir * 2.5f * sc, cy + 4.2f * sc
		};
		atom_draw_polyline(s, pts, 3, 1.7f * sc, ic);
	}
}

static void show_editor(atom_widget *widget, void *arg);
static void map_location(atom_widget *widget, void *arg);

static void run_wx_pending(void *unused)
{
	(void)unused;
	if (!page)
		return;
	enum wx_pending p = page->pending;
	page->pending = WX_PEND_NONE;
	if (p == WX_PEND_LOC) {
		show_editor(NULL, NULL);
	} else if (p == WX_PEND_MAP) {
		map_location(NULL, NULL);
	} else if (p == WX_PEND_REFRESH) {
		weather_refresh();
	} else if (p == WX_PEND_CLOSE && page->close_cb) {
		page->close_cb();
	} else if ((p == WX_PEND_PREV || p == WX_PEND_NEXT) && page->hourly_canvas) {
		double step = atom_widget_px(page->hourly_canvas, 74) * 5;
		double next = page->scroll_x + (p == WX_PEND_NEXT ? step : -step);
		if (next < 0) next = 0;
		if (next > page->max_scroll) next = page->max_scroll;
		page->scroll_x = next;
		atom_canvas_redraw(page->hourly_canvas);
	}
}

static bool input_wx_icon(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	struct wx_icon_btn *b = data;
	if (!page)
		return false;
	if (in->type == ATOM_CANVAS_MOTION) {
		atom_canvas_cursor_set(canvas, ATOM_CANVAS_CURSOR_POINTER);
		if (!b->hovered) {
			b->hovered = true;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_LEAVE) {
		if (b->hovered) {
			b->hovered = false;
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_PRESS && in->button == ATOM_POINTER_LEFT) {
		if (page->pending == WX_PEND_NONE) {
			page->pending = b->action;
			atom_loop_defer(atom_main_loop(), run_wx_pending, NULL);
		}
		return true;
	}
	return false;
}

static atom_widget *add_wx_icon(atom_widget *parent, enum wx_icon_kind kind,
	enum wx_pending action, int size, const char *tip)
{
	struct wx_icon_btn *b = g_new0(struct wx_icon_btn, 1);
	b->kind = kind;
	b->action = action;
	atom_widget *c = atom_canvas_add(parent, draw_wx_icon, b);
	if (!c || atom_on(c, ATOM_DESTROY, free_wx_icon, b) != 0) {
		atom_del(c);
		g_free(b);
		return NULL;
	}
	atom_min_size(c, size, size);
	atom_canvas_input_set(c, input_wx_icon, b);
	atom_canvas_cursor_set(c, ATOM_CANVAS_CURSOR_POINTER);
	if (tip)
		atom_tooltip_set(c, tip);
	return c;
}

static void populate_panel_data(gint64 now_sec)
{
	if (!page)
		return;
	bool use_f = imperial();

	/* 1. Hero data */
	struct conditions cur = current();
	memset(&page->hero, 0, sizeof(page->hero));
	page->hero.valid = isfinite(cur.temp);
	page->hero.icon = cur.night ? cur.weather.night : cur.weather.day;
	if (page->hero.valid) {
		double t = use_f ? cur.temp * 1.8 + 32.0 : cur.temp;
		g_snprintf(page->hero.temp_num, sizeof(page->hero.temp_num), "%.0f", round(t));
		g_snprintf(page->hero.temp_unit, sizeof(page->hero.temp_unit), "%s", use_f ? "°F" : "°C");
		/* Prefer specific WMO description when Open-Meteo current code is available */
		json_object *meteo = key(data[FORECAST], "current");
		double mcode = number(key(meteo, "weather_code"));
		const char *desc = isfinite(mcode) ? wmo_description(mcode) : cur.description;
		g_strlcpy(page->hero.desc, desc && *desc ? desc : "Weather", sizeof(page->hero.desc));

		g_autofree char *fl = temperature(cur.feels);
		g_snprintf(page->hero.feels, sizeof(page->hero.feels), "Feels: %s", fl);
		g_autofree char *hum = chance(cur.humidity);
		g_snprintf(page->hero.humidity, sizeof(page->hero.humidity), "Humidity: %s", hum);

		g_autofree char *wnd = measure(use_f ? cur.wind * 0.621371 : cur.wind,
			use_f ? " mph" : " km/h");
		const char *const dirs[] = {"N","NNE","NE","ENE","E","ESE","SE","SSE",
			"S","SSW","SW","WSW","W","WNW","NW","NNW"};
		const char *dir = cur.direction >= 0 && cur.direction <= 360 ?
			dirs[(unsigned)round(cur.direction / 22.5) % 16] : "";
		g_snprintf(page->hero.wind, sizeof(page->hero.wind), "Wind: %s%s%s", wnd, *dir ? " " : "", dir);
	}
	g_free(cur.description);

	/* Find today's daily slot for H/L and Rain% */
	g_autofree char *today_iso = local_iso(now_sec);
	size_t n_days = count(key(key(data[FORECAST], "daily"), "time"), 10);
	size_t slot = 0;
	while (slot < n_days && strncmp(str(daily("time", slot)), today_iso, 10) < 0)
		slot++;
	if (slot < n_days) {
		double hi = number(daily("temperature_2m_max", slot));
		double lo = number(daily("temperature_2m_min", slot));
		if (isfinite(hi) && isfinite(lo)) {
			double hv = use_f ? hi * 1.8 + 32.0 : hi;
			double lv = use_f ? lo * 1.8 + 32.0 : lo;
			g_snprintf(page->hero.hi_lo, sizeof(page->hero.hi_lo),
				"H: %.0f° / L: %.0f°", round(hv), round(lv));
		}
		g_autofree char *rn = chance(number(daily("precipitation_probability_max", slot)));
		g_snprintf(page->hero.rain, sizeof(page->hero.rain), "Rain: %s", rn);
	} else {
		g_strlcpy(page->hero.rain, "Rain: —", sizeof(page->hero.rain));
	}

	/* 2. Hourly strip items */
	struct forecast_row rows[260];
	size_t used = hourly_rows(rows, now_sec);
	json_object *hourly = key(data[FORECAST], "hourly");
	page->hourly_count = 0;
	page->hourly_low = INFINITY;
	page->hourly_high = -INFINITY;
	char prev_date[6] = "";
	for (size_t i = 0; i < used && page->hourly_count < MAX_HOURLY_ITEMS; i++) {
		struct forecast_row *row = &rows[i];
		struct hourly_item *it = &page->hourly[page->hourly_count++];
		memset(it, 0, sizeof(*it));
		char cur_date[6];
		g_snprintf(cur_date, sizeof(cur_date), "%.2s/%.2s", row->time + 5, row->time + 8);
		if (i == 0 || strcmp(cur_date, prev_date) != 0) {
			g_strlcpy(it->date_label, cur_date, sizeof(it->date_label));
			g_strlcpy(prev_date, cur_date, sizeof(prev_date));
		}
		if (row->solar) {
			it->is_solar = true;
			format_12h(row->time, true, it->time_label, sizeof(it->time_label));
			it->icon = row->solar == 1 ? "\uf185" : "\ue32b";
			g_strlcpy(it->temp_label, row->solar == 1 ? "Sunrise" : "Sunset", sizeof(it->temp_label));
			it->temp_val = NAN;
			continue;
		}
		size_t k = row->index;
		format_12h(row->time, false, it->time_label, sizeof(it->time_label));
		double code = number(at(key(hourly, "weather_code"), k));
		bool night = number(at(key(hourly, "is_day"), k)) == 0;
		struct condition c = condition(code, true);
		it->icon = night ? c.night : c.day;
		double tc = number(at(key(hourly, "temperature_2m"), k));
		it->temp_val = tc;
		if (isfinite(tc)) {
			double tv = use_f ? tc * 1.8 + 32.0 : tc;
			g_snprintf(it->temp_label, sizeof(it->temp_label), "%.0f°", round(tv));
			page->hourly_low = MIN(page->hourly_low, tc);
			page->hourly_high = MAX(page->hourly_high, tc);
		} else {
			g_strlcpy(it->temp_label, "—", sizeof(it->temp_label));
		}
		double rp = number(at(key(hourly, "precipitation_probability"), k));
		it->rain_pct = isfinite(rp) ? (int)CLAMP(round(rp), 0, 100) : 0;
		double mm = number(at(key(hourly, "precipitation"), k));
		if (!isfinite(mm) || mm <= 0.005) {
			g_strlcpy(it->rain_amt, "0", sizeof(it->rain_amt));
		} else if (use_f) {
			g_snprintf(it->rain_amt, sizeof(it->rain_amt), "%.2f\"", mm * 0.0393701);
		} else {
			g_snprintf(it->rain_amt, sizeof(it->rain_amt), "%.1fmm", mm);
		}
	}

	/* 3. 10-day outlook items */
	page->daily_count = 0;
	for (size_t i = slot; i < n_days && page->daily_count < MAX_DAILY_ITEMS; i++) {
		const char *day = str(daily("time", i));
		if (strlen(day) != 10)
			continue;
		struct daily_item *d = &page->daily[page->daily_count];
		memset(d, 0, sizeof(*d));
		d->is_today = (page->daily_count == 0);
		format_day_label(day, d->is_today, d->day_label, sizeof(d->day_label));
		double code = number(daily("weather_code", i));
		d->icon = condition(code, true).day;
		g_strlcpy(d->desc, wmo_description(code), sizeof(d->desc));
		double rp = number(daily("precipitation_probability_max", i));
		d->rain_pct = isfinite(rp) ? (int)CLAMP(round(rp), 0, 100) : 0;
		double lo = number(daily("temperature_2m_min", i));
		double hi = number(daily("temperature_2m_max", i));
		if (isfinite(lo))
			g_snprintf(d->low_label, sizeof(d->low_label), "%.0f°", round(use_f ? lo * 1.8 + 32.0 : lo));
		else
			g_strlcpy(d->low_label, "—", sizeof(d->low_label));
		if (isfinite(hi))
			g_snprintf(d->high_label, sizeof(d->high_label), "%.0f°", round(use_f ? hi * 1.8 + 32.0 : hi));
		else
			g_strlcpy(d->high_label, "—", sizeof(d->high_label));
		page->daily_count++;
	}
}

static const char *forecast_status(gint64 now)
{
	/* With pinned coordinates Open-Meteo supplies current, hourly and daily
	 * weather; do not warn when wttr.in times out or rate-limits. */
	int first = place.pinned ? FORECAST : REPORT;
	bool stale = false;
	for (int i = first; i <= FORECAST; i++)
		stale |= timestamps[i] && now / 1000 - timestamps[i] > refresh_minutes * 120000LL;
	if ((!place.pinned && failed[REPORT]) || failed[FORECAST])
		return data[REPORT] || data[FORECAST] ? "Update failed · Showing available data" : "Weather update failed";
	if (stale)
		return offline ? "Offline · Forecast may be outdated" : "Forecast may be outdated";
	if (offline) return "Offline forecast";
	return (!place.pinned && jobs[REPORT]) || jobs[FORECAST] ? "Updating weather…" : "";
}

static void render_panel(void)
{
	if (!page) return;
	gint64 now = g_get_real_time();
	const char *status = forecast_status(now);
	atom_label_text_set(page->status, status);
	atom_visible_set(page->status, *status);
	if (page->map_btn)
		atom_visible_set(page->map_btn, place.pinned);
	if (page->loc_btn) {
		g_autofree char *loc = place_label();
		g_autofree char *loc_lbl = g_strdup_printf("\uf041  %s", loc);
		atom_button_text_set(page->loc_btn, loc_lbl);
	}
	populate_panel_data(now / G_USEC_PER_SEC);
	if (page->hero_canvas)
		atom_canvas_redraw(page->hero_canvas);
	if (page->hourly_canvas)
		atom_canvas_redraw(page->hourly_canvas);
	if (page->daily_canvas) {
		int h = (int)(page->daily_count > 0 ? page->daily_count * 34 : 36);
		atom_min_size(page->daily_canvas, 500, h);
		atom_canvas_redraw(page->daily_canvas);
	}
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
	if (page->hourly_canvas)
		atom_focus(page->hourly_canvas);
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

static void panel_destroyed(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	g_clear_pointer(&page, g_free);
	cancel(SEARCH);
	reset_choices();
}

bool weather_panel(atom_widget *parent, void (*close_cb)(void))
{
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root || atom_on(root, ATOM_DESTROY, panel_destroyed, NULL) != 0) {
		atom_del(root);
		return false;
	}
	page = g_new0(struct panel, 1);
	page->root = root;
	page->close_cb = close_cb;
	atom_expand(root, 1, 1);
	atom_box_padding_set(parent, 0);
	atom_box_padding_set(root, 0);
	atom_box_spacing_set(root, 8);

	/* Header row: Location pill on left; Map, Refresh, Close vector icons on right */
	atom_widget *hdr = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 6);
	page->loc_btn = button(hdr, "\uf041  Weather", show_editor, NULL);
	if (page->loc_btn)
		atom_tooltip_set(page->loc_btn, "Change location");
	atom_widget *hdr_sp = atom_label_add(hdr, "");
	atom_expand(hdr_sp, 1, 0);
	page->map_btn = add_wx_icon(hdr, WX_ICO_MAP, WX_PEND_MAP, 28, "Open location on map");
	add_wx_icon(hdr, WX_ICO_REFRESH, WX_PEND_REFRESH, 28, "Refresh weather");
	if (close_cb)
		add_wx_icon(hdr, WX_ICO_CLOSE, WX_PEND_CLOSE, 28, "Close");

	/* Inline collapsible location editor */
	page->editor = atom_box_add(root, ATOM_VERTICAL);
	atom_style(page->editor, "card");
	atom_box_spacing_set(page->editor, 6);
	page->entry = atom_entry_add(page->editor);
	page->editor_status = atom_label_add(page->editor, "");
	atom_label_wrap_set(page->editor_status, true);
	atom_style(page->editor_status, "muted");
	page->choices = atom_box_add(page->editor, ATOM_VERTICAL);
	atom_box_padding_set(page->choices, 0);
	atom_widget *edit_actions = atom_box_add(page->editor, ATOM_HORIZONTAL);
	atom_box_padding_set(edit_actions, 0);
	atom_box_spacing_set(edit_actions, 6);
	atom_style(button(edit_actions, "Search", search, NULL), "accent");
	button(edit_actions, "Auto-detect", save_choice, NULL);
	button(edit_actions, "Cancel", hide_editor, NULL);
	atom_entry_placeholder_set(page->entry, "City, US ZIP, or latitude, longitude");
	atom_on(page->entry, ATOM_CHANGED, search_changed, NULL);
	atom_on(page->entry, ATOM_ACTIVATED, search, NULL);
	atom_visible_set(page->editor, false);
	atom_scope_key(page->editor, 0, ATOM_KEY_ESC, hide_editor, NULL);

	/* Status line (only visible when updating/offline/failed) */
	page->status = atom_label_add(root, "");
	atom_label_wrap_set(page->status, true);
	atom_style(page->status, "muted");

	/* Scrollable main body */
	atom_widget *scroller = atom_scroller_add(root);
	atom_expand(scroller, 1, 1);
	atom_scroller_policy_set(scroller, ATOM_SCROLL_OFF, ATOM_SCROLL_AUTO);
	atom_scroller_keyboard_set(scroller, true);
	atom_widget *content = atom_box_add(scroller, ATOM_VERTICAL);
	atom_box_padding_set(content, 0);
	atom_box_spacing_set(content, 10);

	/* Hero current conditions card */
	page->hero_canvas = atom_canvas_add(content, draw_hero_card, NULL);
	if (page->hero_canvas) {
		atom_expand(page->hero_canvas, 1, 0);
		atom_min_size(page->hero_canvas, 510, 102);
	}

	/* HOURLY · NEXT 48 HOURS header + arrows */
	atom_widget *h_hdr = atom_box_add(content, ATOM_HORIZONTAL);
	atom_box_padding_set(h_hdr, 0);
	atom_box_spacing_set(h_hdr, 4);
	atom_widget *h_lbl = atom_label_add(h_hdr, "HOURLY · NEXT 48 HOURS");
	atom_style(h_lbl, "muted");
	atom_expand(h_lbl, 1, 0);
	page->hourly_prev = add_wx_icon(h_hdr, WX_ICO_PREV, WX_PEND_PREV, 22, "Scroll earlier");
	page->hourly_next = add_wx_icon(h_hdr, WX_ICO_NEXT, WX_PEND_NEXT, 22, "Scroll later");

	/* Interactive horizontal hourly strip */
	page->hourly_canvas = atom_canvas_add(content, draw_hourly_strip, NULL);
	if (page->hourly_canvas) {
		atom_expand(page->hourly_canvas, 1, 0);
		atom_min_size(page->hourly_canvas, 510, 184);
		atom_canvas_input_set(page->hourly_canvas, input_hourly_strip, NULL);
		atom_canvas_cursor_set(page->hourly_canvas, ATOM_CANVAS_CURSOR_GRAB);
	}
	atom_widget *h_cap = atom_label_add(content, "Precipitation chance / amount · Drag or use arrows");
	atom_style(h_cap, "muted");

	atom_separator_add(content);

	/* 10-DAY OUTLOOK */
	atom_widget *d_lbl = atom_label_add(content, "10-DAY OUTLOOK");
	atom_style(d_lbl, "muted");
	page->daily_canvas = atom_canvas_add(content, draw_daily_outlook, NULL);
	if (page->daily_canvas) {
		atom_expand(page->daily_canvas, 1, 0);
		atom_min_size(page->daily_canvas, 510, 240);
	}

	publish();
	if (page->hourly_canvas)
		atom_focus(page->hourly_canvas);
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

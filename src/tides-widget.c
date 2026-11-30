/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native fred.tides: sea level from Open-Meteo Marine, the next highs and
 * lows, and a 24-hour curve that the pointer and keyboard can scrub. It
 * keeps the stock widget's location file, units and helper commands. */
#define _GNU_SOURCE
#include "tides-widget.h"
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

#define CACHE_FILE "tides-cache.json"
#define WAVE "\xf3\xb0\x9e\x8d" /* U+F078D, nf-md-waves */
#define M_TO_FT 3.280839895
enum { REPORT_LIMIT = 256 * 1024, SEARCH_LIMIT = 64 * 1024, CACHE_LIMIT = 320 * 1024,
	TEXT_LIMIT = 256, SAMPLE_LIMIT = 400, EVENT_LIMIT = 128 };
enum { HOUR = 3600, REFRESH = 3 * HOUR, STALE = 6 * HOUR, BEFORE = 6 * HOUR,
	SPAN = 24 * HOUR, STEP = 15 * 60 };
enum request { REPORT, SEARCH, NOTICE, REQUEST_COUNT };

struct place {
	char *name, *region;
	double lat, lon;
	bool feet, set;
};

struct tide {
	gint64 t;
	double h;
	bool high;
};

struct panel {
	bool editing, scrubbing;
	gint64 scrub;
	atom_widget *title, *readout, *canvas, *day, *rows, *status, *units, *edit;
	atom_widget *editor, *entry, *choices, *editor_status;
};

/* Where each watched location file was last seen, to skip rereading it. */
struct seen {
	dev_t dev;
	ino_t ino;
	off_t size;
	struct timespec mtime;
	bool exists;
};

static tam_loop_t *loop;
static tam_exec_proc_t *jobs[REQUEST_COUNT];
static int pump_timer;
static struct panel *page;
static struct place place, choices[5];
static bool own_place;
static struct seen seen_tides, seen_weather;
static double seen_lat = NAN, seen_lon = NAN;
static char *query, *tides_path, *weather_path, *native_cache, *stock_cache;
static char *label, *tooltip, *summary;
static json_object *report;
static gint64 stamp; /* ms since the epoch */
static gint64 start; /* the first sample, seconds since the epoch */
static size_t samples;
static double heights[SAMPLE_LIMIT];
static struct tide events[EVENT_LIMIT];
static size_t event_count;
static gint64 due, display_minute;
static unsigned retries;
static bool enabled, offline, failed;
static void (*changed_cb)(void);
static void publish(void);
static void reload_location(bool force);

/* JSON and file helpers, as in the weather widget. */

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

/* The model. Times are seconds since the epoch; heights are metres. */

/* Open-Meteo gives wall-clock times at the place; utc_offset_seconds turns
 * them into instants, so a place in another zone lines up with now. */
static bool sample_time(const char *text, double offset, gint64 *out)
{
	int y, mo, d, h, mi, used = 0;
	if (strlen(text) != 16 ||
	    sscanf(text, "%4d-%2d-%2dT%2d:%2d%n", &y, &mo, &d, &h, &mi, &used) != 5 || used != 16)
		return false;
	GDateTime *utc = g_date_time_new_utc(y, mo, d, h, mi, 0);
	if (!utc)
		return false;
	*out = g_date_time_to_unix(utc) - (gint64)offset;
	g_date_time_unref(utc);
	return true;
}

/* Read a payload into a start time and hourly heights. Missing heights are
 * NAN; inland places have no heights at all. */
static bool load_samples(json_object *payload, gint64 *first, double *out, size_t *n)
{
	json_object *hourly = key(payload, "hourly");
	json_object *times = key(hourly, "time"), *levels = key(hourly, "sea_level_height_msl");
	double offset = number(key(payload, "utc_offset_seconds"));
	size_t length = count(times, SAMPLE_LIMIT + 1);
	if (!isfinite(offset) || fabs(offset) > 86400 || length < 3 || length > SAMPLE_LIMIT ||
	    count(levels, SAMPLE_LIMIT + 1) != length)
		return false;
	gint64 t0 = 0;
	for (size_t i = 0; i < length; i++) {
		gint64 t;
		if (!sample_time(str(at(times, i)), offset, &t))
			return false;
		if (i == 0)
			t0 = t;
		else if (t != t0 + (gint64)i * HOUR)
			return false;
		json_object *level = at(levels, i);
		double h = level ? number(level) : NAN;
		if (out)
			out[i] = isfinite(h) && fabs(h) <= 100 ? h : NAN;
	}
	*first = t0;
	*n = length;
	return true;
}

static bool valid_payload(json_object *payload)
{
	gint64 first;
	size_t n;
	return payload && !json_object_get_boolean(key(payload, "error")) &&
		load_samples(payload, &first, NULL, &n);
}

/* Local extrema of the hourly series, each refined by a parabola through
 * its neighbours for minute-level times. */
static void find_events(void)
{
	event_count = 0;
	for (size_t i = 1; i + 1 < samples && event_count < EVENT_LIMIT; i++) {
		double a = heights[i - 1], b = heights[i], c = heights[i + 1];
		if (!isfinite(a) || !isfinite(b) || !isfinite(c))
			continue;
		bool high = b > a && b >= c, low = b < a && b <= c;
		if (!high && !low)
			continue;
		double denom = a - 2 * b + c;
		double shift = denom == 0 ? 0 : CLAMP((a - c) / (2 * denom), -1, 1);
		events[event_count++] = (struct tide){
			start + (gint64)i * HOUR + (gint64)lround(shift * HOUR),
			b - (a - c) * shift / 4, high};
	}
}

static void apply_report(json_object *payload, gint64 when)
{
	gint64 first;
	size_t n;
	if (!load_samples(payload, &first, heights, &n))
		return;
	json_object_put(report);
	report = json_object_get(payload);
	stamp = when;
	start = first;
	samples = n;
	find_events();
}

static void clear_report(void)
{
	g_clear_pointer(&report, json_object_put);
	stamp = start = 0;
	samples = event_count = 0;
}

static bool has_heights(void)
{
	for (size_t i = 0; i < samples; i++)
		if (isfinite(heights[i])) return true;
	return false;
}

/* Sea level on the curve: a Catmull-Rom spline through the samples. */
static double smooth_at(double t)
{
	if (samples < 2) return NAN;
	double pos = (t - (double)start) / HOUR;
	if (pos < 0 || pos > (double)samples - 1) return NAN;
	size_t i = (size_t)pos;
	if (i >= samples - 1) i = samples - 2;
	double f = pos - (double)i;
	double p1 = heights[i], p2 = heights[i + 1];
	double p0 = i > 0 ? heights[i - 1] : p1, p3 = i + 2 < samples ? heights[i + 2] : p2;
	return 0.5 * (2 * p1 + (-p0 + p2) * f + (2 * p0 - 5 * p1 + 4 * p2 - p3) * f * f +
		(-p0 + 3 * p1 - 3 * p2 + p3) * f * f * f);
}

/* Sea level at an instant. The stock widget interpolated linearly here
 * and along the spline on its curve, so its readout and curve could
 * disagree by a tenth; both use the spline now. */
static double height_at(gint64 t)
{
	return smooth_at((double)t);
}

static size_t upcoming(gint64 now, const struct tide **out, size_t max)
{
	size_t n = 0;
	for (size_t i = 0; i < event_count && n < max; i++)
		if (events[i].t > now) out[n++] = &events[i];
	return n;
}

static int local_day_offset(gint64 t, int days)
{
	g_autoptr(GDateTime) local = g_date_time_new_from_unix_local(t);
	if (!local) return 0;
	g_autoptr(GDateTime) shifted = days ? g_date_time_add_days(local, days) : g_date_time_ref(local);
	if (!shifted) return 0;
	int y, m, d;
	g_date_time_get_ymd(shifted, &y, &m, &d);
	return y * 10000 + m * 100 + d;
}

static int local_day(gint64 t)
{
	return local_day_offset(t, 0);
}

static double today_range(gint64 now)
{
	int today = local_day(now);
	double high = -INFINITY, low = INFINITY;
	for (size_t i = 0; i < event_count; i++) {
		if (local_day(events[i].t) != today) continue;
		if (events[i].high) high = fmax(high, events[i].h);
		else low = fmin(low, events[i].h);
	}
	return isfinite(high) && isfinite(low) ? high - low : NAN;
}

/* Four tides for the cards: today's, or tomorrow's once today's last tide
 * has passed, topped up with the ones that follow. */
static size_t four_tides(gint64 now, const struct tide *out[4], bool *tomorrow)
{
	int today = local_day(now), next_day = local_day_offset(now, 1);
	bool remaining = false, any_tomorrow = false;
	for (size_t i = 0; i < event_count; i++) {
		int day = local_day(events[i].t);
		remaining |= day == today && events[i].t > now;
		any_tomorrow |= day == next_day;
	}
	*tomorrow = !remaining && any_tomorrow;
	int wanted = *tomorrow ? next_day : today;
	size_t n = 0;
	gint64 last = now;
	for (size_t i = 0; i < event_count && n < 4; i++)
		if (local_day(events[i].t) == wanted) {
			out[n++] = &events[i];
			last = events[i].t;
		}
	for (size_t i = 0; i < event_count && n < 4; i++)
		if (events[i].t > last) out[n++] = &events[i];
	return n;
}

/* The highest high and lowest low in the chart window, or the curve's
 * extremes when the window holds no turning point. */
static void chart_extrema(gint64 from, gint64 to, double *high, double *low)
{
	*high = -INFINITY;
	*low = INFINITY;
	for (size_t i = 0; i < event_count; i++) {
		if (events[i].t < from - 1800 || events[i].t > to + 1800) continue;
		if (events[i].high) *high = fmax(*high, events[i].h);
		else *low = fmin(*low, events[i].h);
	}
	if (isfinite(*high) && isfinite(*low)) return;
	for (gint64 t = from; t <= to; t += STEP) {
		double v = smooth_at((double)t);
		if (!isfinite(v)) continue;
		if (!isfinite(*high) || v > *high) *high = v;
		if (!isfinite(*low) || v < *low) *low = v;
	}
}

/* Text. */

static char *height_text(double metres, bool sign, bool unit)
{
	if (!isfinite(metres)) return g_strdup("");
	double v = place.feet ? metres * M_TO_FT : metres;
	const char *u = unit ? (place.feet ? "ft" : "m") : "";
	if (fabs(v) < 0.05) return g_strdup_printf("0.0%s", u);
	return sign ? g_strdup_printf("%c%.1f%s", v > 0 ? '+' : '-', fabs(v), u) :
		g_strdup_printf("%.1f%s", fabs(v), u);
}

static char *clock_text(gint64 t)
{
	GDateTime *local = g_date_time_new_from_unix_local(t);
	char *text = local ? g_date_time_format(local, "%H:%M") : g_strdup("");
	if (local) g_date_time_unref(local);
	return text;
}

static char *place_text(void)
{
	if (!place.set) return g_strdup("");
	const char *name = place.name && *place.name ? place.name : "Pinned location";
	if (strchr(name, ',') || !place.region || !*place.region ||
	    !g_ascii_strcasecmp(name, place.region))
		return g_strdup(name);
	return g_strdup_printf("%s, %s", name, place.region);
}

static char *title_text(void)
{
	g_autofree char *where = place_text();
	return *where ? g_strconcat("Tides for ", where, NULL) : g_strdup("Tides");
}

static const char *trend(gint64 now)
{
	const struct tide *next[1];
	if (!upcoming(now, next, 1)) return "";
	return next[0]->high ? "Rising" : "Falling";
}

static char *briefing(gint64 now)
{
	GString *text = g_string_new(NULL);
	g_autofree char *title = title_text();
	g_string_append(text, title);
	double current = height_at(now);
	const char *direction = trend(now);
	if (isfinite(current) && *direction) {
		g_autofree char *level = height_text(current, true, true);
		g_string_append_printf(text, "\nSea Level %s (%s)", level, direction);
	}
	const struct tide *next[2];
	size_t n = upcoming(now, next, 2);
	for (size_t i = 0; i < n; i++) {
		g_autofree char *level = height_text(next[i]->h, true, true);
		g_autofree char *when = clock_text(next[i]->t);
		g_string_append_printf(text, "\nNext %s Tide %s at %s",
			next[i]->high ? "High" : "Low", level, when);
	}
	return g_string_free(text, false);
}

static const char *status_text(gint64 now)
{
	static char buf[160];
	if (!place.set)
		return "Choose Location to set a coastal place.";
	if (!samples) {
		if (jobs[REPORT] || (!failed && !offline)) return "Fetching tide forecast…";
		return offline ? "Tide forecast unavailable offline" : "Tide forecast unavailable";
	}
	if (!has_heights())
		return "No sea-level forecast here. Choose a coastal location.";
	if (!isfinite(height_at(now)))
		return "The tide forecast does not cover now.";
	if (now - stamp / 1000 > STALE) {
		g_autofree char *when = clock_text(stamp / 1000);
		snprintf(buf, sizeof(buf), "Tide forecast outdated (updated %s)", when);
		return buf;
	}
	return "";
}

/* Cache. */

static bool cache_entry(json_object *cache, gint64 *when)
{
	double value = number(key(cache, "updatedAt"));
	if (!isfinite(value) || value <= 0 || value > g_get_real_time() / 1000.0 + 60000)
		return false;
	*when = (gint64)value;
	return true;
}

static void load_cache(void)
{
	int dir = cache_dir(native_cache);
	if (dir < 0)
		return;
	json_object *cache = read_json(dir, CACHE_FILE, CACHE_LIMIT, true);
	close(dir);
	gint64 when;
	json_object *payload = key(cache, "data");
	if (number(key(cache, "version")) == 1 && query &&
	    !g_strcmp0(str(key(cache, "location")), query) &&
	    cache_entry(cache, &when) && when > stamp && valid_payload(payload))
		apply_report(payload, when);
	json_object_put(cache);
}

/* The stock widget's cache, used only when it is private and for the same
 * place. */
static void load_stock_cache(void)
{
	int dir = cache_dir(stock_cache);
	if (dir < 0)
		return;
	json_object *cache = read_json(dir, "cache.json", CACHE_LIMIT, true);
	close(dir);
	json_object *where = key(cache, "location"), *payload = key(cache, "report");
	double lat = number(key(where, "latitude")), lon = number(key(where, "longitude"));
	g_autofree char *pin = coordinates(lat, lon) ? coordinate_text(lat, lon) : NULL;
	GDateTime *updated = g_date_time_new_from_iso8601(str(key(cache, "updatedAt")), NULL);
	gint64 when = updated ? g_date_time_to_unix(updated) * 1000 : 0;
	if (updated) g_date_time_unref(updated);
	if (pin && query && !strcmp(pin, query) && when > stamp &&
	    when <= g_get_real_time() / 1000 + 60000 && valid_payload(payload))
		apply_report(payload, when);
	json_object_put(cache);
}

static void save_cache(void)
{
	if (!native_cache || !report || !query || !tam_fs_mkdir_p(native_cache, 0700))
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
	json_object_object_add(cache, "location", json_object_new_string(query));
	json_object_object_add(cache, "updatedAt", json_object_new_int64(stamp));
	json_object_object_add(cache, "data", json_object_get(report));
	const char *bytes = json_object_to_json_string_ext(cache, JSON_C_TO_STRING_PLAIN);
	size_t length = strlen(bytes);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *tmp = g_strdup_printf(".tides-%s", uuid);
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

/* Jobs. */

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
	if (kind == NOTICE) {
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
	return start_job(kind, args, (int)seconds * 1000 + 250, cap);
}

static char *helper(const char *command)
{
	const char *bin = g_getenv("TAMLINUX_BIN");
	if (bin && *bin) return g_path_is_absolute(bin) ? g_build_filename(bin, command, NULL) : NULL;
	return g_build_filename(g_get_home_dir(), ".local", "bin", command, NULL);
}

static void tick(void)
{
	if (!enabled || offline || !query || jobs[REPORT]) return;
	gint64 now = g_get_monotonic_time();
	if (!due || now < due) return;
	char *comma = strchr(query, ',');
	g_autofree char *lat = g_strndup(query, (size_t)(comma - query));
	g_autofree char *url = g_strdup_printf("https://marine-api.open-meteo.com/v1/marine"
		"?latitude=%s&longitude=%s&hourly=sea_level_height_msl&forecast_days=3&timezone=auto",
		lat, comma + 1);
	due = curl(REPORT, url, 10, REPORT_LIMIT) ? 0 : now + 60 * G_USEC_PER_SEC;
}

/* Fetch soon, or when the cached forecast reaches its refresh age. */
static void schedule_from_cache(void)
{
	gint64 age = stamp ? g_get_real_time() / 1000 - stamp : -1;
	gint64 wait = age >= 0 && age < REFRESH * 1000LL ? REFRESH * 1000LL - age : 0;
	due = g_get_monotonic_time() + wait * 1000 + 1;
}

void tides_refresh(void)
{
	if (!enabled || offline || !query) return;
	if (!jobs[REPORT]) {
		retries = 0;
		due = g_get_monotonic_time();
	}
	tick();
	publish();
}

static void request_finished(json_object *payload)
{
	bool ok = valid_payload(payload);
	gint64 delay = REFRESH;
	if (ok) {
		apply_report(payload, g_get_real_time() / 1000);
		save_cache();
		retries = 0;
	} else if (retries < 3) {
		delay = 5LL << retries++;
	} else {
		retries = 0;
	}
	failed = !ok;
	due = g_get_monotonic_time() + delay * G_USEC_PER_SEC;
	publish();
}

/* Location. */

static void place_clear(struct place *p)
{
	g_clear_pointer(&p->name, g_free);
	g_clear_pointer(&p->region, g_free);
	p->set = false;
}

static struct place read_place(const char *path)
{
	json_object *config = path ? read_json(AT_FDCWD, path, 4096, false) : NULL;
	const char *unit = str(key(config, "unit"));
	struct place p = {
		.name = plain(str(key(config, "name"))),
		.region = plain(str(key(config, "region"))),
		.lat = number(key(config, "latitude")),
		.lon = number(key(config, "longitude")),
		.feet = !strcmp(unit, "ft") || !strcmp(unit, "feet") || !strcmp(unit, "imperial"),
	};
	p.set = coordinates(p.lat, p.lon);
	json_object_put(config);
	return p;
}

static bool file_changed(const char *path, struct seen *last)
{
	struct stat st;
	struct seen now = {0};
	if (path && stat(path, &st) == 0)
		now = (struct seen){st.st_dev, st.st_ino, st.st_size, st.st_mtim, true};
	bool changed = now.exists != last->exists || now.dev != last->dev ||
		now.ino != last->ino || now.size != last->size ||
		now.mtime.tv_sec != last->mtime.tv_sec || now.mtime.tv_nsec != last->mtime.tv_nsec;
	*last = now;
	return changed;
}

static bool same(double a, double b)
{
	return a == b || (isnan(a) && isnan(b));
}

/* Use tides.json when it has coordinates; otherwise follow the weather
 * location, including the one weather detected. */
static void reload_location(bool force)
{
	const char *area_name = "", *area_region = "";
	double lat = NAN, lon = NAN;
	bool area = weather_area(&area_name, &area_region, &lat, &lon);
	bool tides_changed = file_changed(tides_path, &seen_tides);
	bool weather_changed = file_changed(weather_path, &seen_weather);
	bool area_changed = !same(lat, seen_lat) || !same(lon, seen_lon);
	seen_lat = lat;
	seen_lon = lon;
	if (!force && !tides_changed && !weather_changed && !area_changed)
		return;
	struct place next = read_place(tides_path);
	own_place = next.set;
	if (!next.set) {
		place_clear(&next);
		next = read_place(weather_path);
		next.feet = false;
		if (!next.set && area && coordinates(lat, lon)) {
			if (!*next.name) {
				g_free(next.name);
				next.name = plain(area_name);
			}
			next.lat = lat;
			next.lon = lon;
			next.set = true;
		}
		g_free(next.region);
		next.region = area ? plain(area_region) : g_strdup("");
	}
	g_autofree char *pin = next.set ? coordinate_text(next.lat, next.lon) : NULL;
	bool moved = g_strcmp0(pin, query) != 0;
	place_clear(&place);
	place = next;
	if (moved) {
		g_free(query);
		query = g_steal_pointer(&pin);
		cancel(REPORT);
		clear_report();
		failed = false;
		retries = 0;
		due = 0;
		if (query) {
			load_cache();
			if (!report) load_stock_cache();
			schedule_from_cache();
		}
	}
	tick();
	publish();
}

static bool save_place(const char *name, double lat, double lon, bool feet, const char *region)
{
	if (!tides_path || !coordinates(lat, lon)) return false;
	g_autofree char *dir = g_path_get_dirname(tides_path);
	if (!tam_fs_mkdir_p(dir, 0700)) return false;
	json_object *config = json_object_new_object();
	json_object_object_add(config, "name", json_object_new_string(name ? name : ""));
	json_object_object_add(config, "latitude", json_object_new_double(lat));
	json_object_object_add(config, "longitude", json_object_new_double(lon));
	json_object_object_add(config, "unit", json_object_new_string(feet ? "ft" : "m"));
	if (region && *region)
		json_object_object_add(config, "region", json_object_new_string(region));
	g_autofree char *text = g_strconcat(json_object_to_json_string_ext(config,
		JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_SPACED), "\n", NULL);
	json_object_put(config);
	bool ok = tam_fs_write_atomic(tides_path, text, strlen(text), 0, 0600) >= 0;
	reload_location(true);
	return ok;
}

static bool follow_weather(void)
{
	bool ok = tides_path && (unlink(tides_path) == 0 || errno == ENOENT);
	reload_location(true);
	return ok;
}

/* The panel. */

static atom_widget *button(atom_widget *parent, const char *text, atom_cb cb, void *arg)
{
	atom_widget *w = atom_button_add(parent, text);
	if (w && atom_on(w, ATOM_CLICKED, cb, arg) == 0) return w;
	atom_del(w);
	return NULL;
}

static gint64 window_start(gint64 now)
{
	return now - BEFORE;
}

struct plot {
	double x0, x1, top, bottom, low, high;
	gint64 from;
	int scale100;
};

/* Where the curve goes inside the canvas, in canvas-relative device
 * pixels, leaving room for the readout, the time labels and the range bar. */
static struct plot plot_area(atom_widget *canvas, struct atom_rect area, struct atom_font *font)
{
	int k = atom_widget_px(canvas, 100);
	int line = font ? font->line_h : atom_widget_px(canvas, 14);
	struct plot p = {
		.x0 = 12.0 * k / 100,
		.x1 = area.w - (12.0 + 46 + 10) * k / 100,
		.top = line + 6.0 * k / 100,
		.bottom = area.h - line - 8.0 * k / 100,
		.from = window_start(g_get_real_time() / G_USEC_PER_SEC),
		.scale100 = k,
	};
	double low = INFINITY, high = -INFINITY;
	for (gint64 t = p.from; t <= p.from + SPAN; t += 600) {
		double v = smooth_at((double)t);
		if (!isfinite(v)) continue;
		low = fmin(low, v);
		high = fmax(high, v);
	}
	double span = fmax(0.5, high - low);
	p.low = low - span * 0.08;
	p.high = high + span * 0.08;
	return p;
}

static double x_for(const struct plot *p, double t)
{
	return p->x0 + (t - (double)p->from) / SPAN * (p->x1 - p->x0);
}

static double y_for(const struct plot *p, double v)
{
	return p->top + (1 - (v - p->low) / (p->high - p->low)) * (p->bottom - p->top);
}

static atom_color with_alpha(atom_color c, double alpha)
{
	return ((atom_color)lround(CLAMP(alpha, 0, 1) * 255) << 24) | (c & 0xffffffu);
}

static void text_at(struct atom_surface *s, struct atom_font *font, int x, int baseline,
	const char *text, int align, atom_color c)
{
	if (!font || !*text) return;
	size_t len = strlen(text);
	int w = atom_text_width(font, text, len);
	x -= align == 0 ? w / 2 : align > 0 ? w : 0;
	atom_text_draw(s, font, x, baseline, text, len, c);
}

/* Fill under one run of the curve in bands that fade towards the axis,
 * then stroke it. */
static void draw_run(struct atom_surface *s, struct atom_rect a, const struct plot *p,
	const float *xy, size_t n, atom_color accent)
{
	if (n < 2) return;
	g_autofree float *area = g_new(float, 2 * (n + 2));
	memcpy(area, xy, 2 * n * sizeof(float));
	area[2 * n] = xy[2 * n - 2];
	area[2 * n + 1] = (float)(a.y + p->bottom);
	area[2 * n + 2] = xy[0];
	area[2 * n + 3] = (float)(a.y + p->bottom);
	const int bands = 8;
	struct atom_rect clip = s->clip;
	for (int b = 0; b < bands; b++) {
		int y0 = a.y + (int)(p->top + (p->bottom - p->top) * b / bands);
		int y1 = a.y + (int)(p->top + (p->bottom - p->top) * (b + 1) / bands);
		if (b == 0) y0 = a.y;
		atom_draw_clip(s, atom_rect_intersect(clip, (struct atom_rect){a.x, y0, a.w, y1 - y0}));
		atom_draw_polygon(s, area, n + 2, with_alpha(accent, 0.25 - 0.23 * b / (bands - 1)));
	}
	s->clip = clip;
	atom_draw_polyline(s, xy, n, 2.0f * p->scale100 / 100, accent);
}

static void draw_curve(atom_widget *canvas, struct atom_surface *s, struct atom_rect a, void *data)
{
	(void)data;
	atom_color fg = atom_widget_color(canvas, "fg"), muted = atom_widget_color(canvas, "muted");
	atom_color accent = atom_widget_color(canvas, "accent"), grid = atom_widget_color(canvas, "grid");
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_draw_rrect(s, a, atom_widget_px(canvas, 4), bg);
	struct atom_font *font = atom_widget_font(canvas, ATOM_FONT_SANS, 12);
	struct atom_font *bold = atom_widget_font(canvas, ATOM_FONT_SANS_BOLD, 12);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	struct plot p = plot_area(canvas, a, font);
	if (!isfinite(p.low) || p.x1 <= p.x0 || p.bottom <= p.top) return;
	double k = p.scale100 / 100.0;

	/* Grid lines every six hours on the local clock. */
	GDateTime *local = g_date_time_new_from_unix_local(p.from);
	gint64 offset = local ? g_date_time_get_utc_offset(local) / G_USEC_PER_SEC : 0;
	if (local) g_date_time_unref(local);
	gint64 grid_step = 6 * HOUR;
	gint64 first = ((p.from + offset + grid_step - 1) / grid_step) * grid_step - offset;
	for (gint64 t = first; t <= p.from + SPAN; t += grid_step) {
		int x = a.x + (int)lround(x_for(&p, (double)t));
		atom_draw_fill(s, (struct atom_rect){x, a.y + (int)p.top, MAX(1, (int)k),
			(int)(p.bottom - p.top)}, grid);
		g_autofree char *when = clock_text(t);
		text_at(s, font, x, a.y + (int)p.bottom + (font ? font->ascent : 0) + (int)(4 * k),
			when, 0, muted);
	}

	/* The curve, in runs between missing samples. */
	g_autofree float *xy = g_new(float, 2 * 146);
	size_t n = 0;
	for (gint64 t = p.from; t <= p.from + SPAN; t += 600) {
		double v = smooth_at((double)t);
		if (!isfinite(v)) {
			draw_run(s, a, &p, xy, n, accent);
			n = 0;
			continue;
		}
		xy[2 * n] = (float)(a.x + x_for(&p, (double)t));
		xy[2 * n + 1] = (float)(a.y + y_for(&p, v));
		n++;
	}
	draw_run(s, a, &p, xy, n, accent);

	/* The cursor: now, or the scrubbed time. */
	bool scrubbing = page && page->scrubbing;
	gint64 cursor = scrubbing ? page->scrub : now;
	double value = smooth_at((double)cursor);
	if (isfinite(value) && cursor >= p.from && cursor <= p.from + SPAN) {
		double cx = a.x + x_for(&p, (double)cursor), cy = a.y + y_for(&p, value);
		atom_draw_fill(s, (struct atom_rect){(int)lround(cx - k * 0.75), a.y + (int)p.top,
			MAX(1, (int)lround(1.5 * k)), (int)(p.bottom - p.top)}, scrubbing ? accent : fg);
		atom_draw_disc(s, (float)cx, (float)cy, (float)(6.5 * k), bg);
		atom_draw_disc(s, (float)cx, (float)cy, (float)(4.5 * k), accent);
		g_autofree char *when = clock_text(cursor);
		g_autofree char *level = height_text(value, true, true);
		g_autofree char *readout = scrubbing ? g_strdup_printf("%s  %s", when, level) :
			g_strdup_printf("NOW  %s  %s", when, level);
		double plot_w = p.x1 - p.x0, rel = cx - a.x - p.x0;
		int align = rel > plot_w * 0.75 ? 1 : rel < plot_w * 0.25 ? -1 : 0;
		text_at(s, bold ? bold : font, (int)cx, a.y + (int)(p.top - 4 * k), readout, align,
			scrubbing ? accent : fg);
	}

	/* The range bar: highest high to lowest low, with the level marked. */
	double high, low;
	chart_extrema(p.from, p.from + SPAN, &high, &low);
	if (!isfinite(high) || !isfinite(low)) return;
	int bar_cx = a.x + (int)(p.x1 + (10 + 23) * k);
	int line = font ? font->line_h : (int)(14 * k);
	int top = a.y + (int)p.top + line / 2, bottom = a.y + (int)p.bottom - line / 2;
	g_autofree char *high_text = height_text(high, true, true);
	g_autofree char *low_text = height_text(low, true, true);
	text_at(s, font, bar_cx, top - (int)(2 * k), high_text, 0, muted);
	text_at(s, font, bar_cx, bottom + (font ? font->ascent : 0) + (int)(2 * k), low_text, 0, muted);
	int bar_w = MAX(2, (int)lround(6 * k));
	int track_top = top + (int)(4 * k), track_bottom = bottom - (font ? font->ascent : 0) / 2;
	if (track_bottom <= track_top) return;
	atom_draw_rrect(s, (struct atom_rect){bar_cx - bar_w / 2, track_top, bar_w,
		track_bottom - track_top}, bar_w / 2, grid);
	double level = scrubbing ? value : height_at(now);
	if (isfinite(level) && high > low) {
		double frac = CLAMP((level - low) / (high - low), 0, 1);
		double my = track_bottom - frac * (track_bottom - track_top);
		atom_draw_disc(s, (float)bar_cx, (float)my, (float)(4.5 * k), accent);
	}
}

/* The time under x, snapped to now or a turning point within 15 minutes. */
static gint64 time_at(atom_widget *canvas, int x)
{
	struct atom_rect g = atom_geometry(canvas);
	struct plot p = plot_area(canvas, g, atom_widget_font(canvas, ATOM_FONT_SANS, 12));
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	if (p.x1 <= p.x0) return now;
	double frac = CLAMP((x - p.x0) / (p.x1 - p.x0), 0, 1);
	gint64 t = p.from + (gint64)lround(frac * SPAN);
	gint64 best = now;
	for (size_t i = 0; i < event_count; i++)
		if (llabs(events[i].t - t) < llabs(best - t)) best = events[i].t;
	return llabs(best - t) <= STEP ? best : t;
}

static void render_panel(void);

static bool curve_input(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	(void)data;
	if (!page) return false;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC, from = window_start(now);
	switch (in->type) {
	case ATOM_CANVAS_MOTION:
	case ATOM_CANVAS_PRESS:
		page->scrub = time_at(canvas, in->x);
		page->scrubbing = true;
		break;
	case ATOM_CANVAS_LEAVE:
		page->scrubbing = false;
		break;
	case ATOM_CANVAS_RELEASE:
		return true;
	case ATOM_CANVAS_KEY:
		if (in->mods) return false;
		if (in->key == ATOM_KEY_LEFT || in->key == ATOM_KEY_RIGHT) {
			gint64 base = page->scrubbing ? page->scrub : now;
			base = (base / STEP) * STEP + (in->key == ATOM_KEY_RIGHT ? STEP :
				base % STEP ? 0 : -STEP);
			page->scrub = CLAMP(base, from, from + SPAN);
			page->scrubbing = true;
		} else if (in->key == ATOM_KEY_HOME) {
			page->scrubbing = false;
		} else {
			return false;
		}
		break;
	}
	atom_canvas_redraw(canvas);
	return true;
}

static void render_panel(void)
{
	if (!page) return;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autofree char *title = title_text();
	atom_label_text_set(page->title, title);
	atom_button_text_set(page->units, place.feet ? "Units: feet" : "Units: meters");
	double current = height_at(now), range = today_range(now);
	const char *direction = trend(now);
	g_autofree char *level = height_text(current, true, true);
	g_autofree char *span = height_text(range, false, true);
	GString *readout = g_string_new(NULL);
	if (*direction) g_string_append_printf(readout, "Tide %s", direction);
	if (*level) g_string_append_printf(readout, "%sNow %s", readout->len ? " · " : "", level);
	if (*span) g_string_append_printf(readout, "%sRange today %s", readout->len ? " · " : "", span);
	atom_label_text_set(page->readout, readout->str);
	atom_visible_set(page->readout, readout->len > 0);
	g_string_free(readout, true);
	atom_canvas_redraw(page->canvas);
	atom_visible_set(page->canvas, samples > 0 && has_heights());

	const struct tide *cards[4];
	bool tomorrow;
	size_t n = four_tides(now, cards, &tomorrow);
	atom_label_text_set(page->day, tomorrow ? "Tomorrow" : "Today");
	atom_visible_set(page->day, n > 0);
	atom_widget *parent = atom_parent(page->rows);
	atom_del(page->rows);
	page->rows = atom_box_add(parent, ATOM_VERTICAL);
	atom_box_padding_set(page->rows, 0);
	atom_box_spacing_set(page->rows, 2);
	for (size_t i = 0; i < n; i++) {
		g_autofree char *when = clock_text(cards[i]->t);
		g_autofree char *height = height_text(cards[i]->h, true, true);
		g_autofree char *text = g_strdup_printf("%s  %s  %s",
			cards[i]->high ? "High" : "Low ", when, height);
		atom_widget *row = atom_label_add(page->rows, text);
		if (row && cards[i]->t <= now) atom_style(row, "muted");
	}
	const char *status = status_text(now);
	atom_label_text_set(page->status, status);
	atom_visible_set(page->status, *status);
}

static void publish(void)
{
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_free(summary);
	summary = briefing(now);
	g_free(tooltip);
	tooltip = g_strconcat(summary, "\n\nfred.tides v2.0.3", NULL);
	if (changed_cb) changed_cb();
	render_panel();
}

void tides_notify(void)
{
	g_autofree char *command = helper("tam-notification-send");
	g_autofree char *body = summary ? g_strndup(summary, 4096) : NULL;
	const char *args[] = {command, "Tides", body, NULL};
	if (command && body) start_job(NOTICE, args, 15000, 4096);
}

/* The location editor. */

static void reset_choices(void)
{
	for (size_t i = 0; i < G_N_ELEMENTS(choices); i++)
		place_clear(&choices[i]);
	if (!page) return;
	atom_widget *parent = atom_parent(page->choices);
	atom_del(page->choices);
	page->choices = atom_box_add(parent, ATOM_VERTICAL);
	atom_box_padding_set(page->choices, 0);
}

static void hide_editor(atom_widget *widget, void *arg);

static void save_choice(atom_widget *widget, void *arg)
{
	struct place *chosen = arg;
	bool ok = save_place(chosen->name, chosen->lat, chosen->lon, place.feet, chosen->region);
	if (!page) return;
	if (ok) hide_editor(widget, NULL);
	else atom_label_text_set(page->editor_status, "Could not save location");
}

static void follow_button(atom_widget *widget, void *arg)
{
	(void)arg;
	if (!page) return;
	if (follow_weather()) hide_editor(widget, NULL);
	else atom_label_text_set(page->editor_status, "Could not clear the tide location");
}

static void add_choice(size_t n, const char *name, const char *region, double lat, double lon)
{
	if (!*name || !coordinates(lat, lon)) return;
	choices[n] = (struct place){plain(name), plain(region), lat, lon, false, true};
	g_autofree char *title = *choices[n].region ?
		g_strdup_printf("%s, %s", choices[n].name, choices[n].region) : g_strdup(choices[n].name);
	button(page->choices, title, save_choice, &choices[n]);
}

static void search_results(json_object *response)
{
	json_object *items = key(response, "results");
	size_t n = count(items, G_N_ELEMENTS(choices)), shown = 0;
	for (size_t i = 0; i < n; i++) {
		json_object *item = at(items, i);
		const char *region = str(key(item, "admin1"));
		if (!*region) region = str(key(item, "country"));
		add_choice(i, str(key(item, "name")), region,
			number(key(item, "latitude")), number(key(item, "longitude")));
		shown += choices[i].set;
	}
	atom_label_text_set(page->editor_status, shown ? "Choose a beach or harbor" :
		response ? "No locations found" : "Location search failed");
}

static void finished(tam_exec_result_t *result, void *arg)
{
	enum request kind = GPOINTER_TO_INT(arg);
	bool ok = result->exit_code == 0 && !result->timed_out && !result->truncated;
	json_object *payload = ok && kind != NOTICE ? parse(result->stdout_buf, result->stdout_len) : NULL;
	cancel(kind);
	if (kind == REPORT) request_finished(payload);
	if (kind == SEARCH && page) search_results(payload);
	json_object_put(payload);
}

static void search_changed(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	cancel(SEARCH);
	reset_choices();
	if (page) atom_label_text_set(page->editor_status, "");
}

static void search(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	search_changed(NULL, NULL);
	g_autofree char *text = plain(atom_entry_text_get(page->entry));
	if (strlen(text) < 2) {
		atom_label_text_set(page->editor_status, "Enter a beach, harbor or town, or coordinates");
		return;
	}
	g_auto(GStrv) parts = g_strsplit(text, ",", 3);
	if (parts[1] && !parts[2]) {
		char *lat_end, *lon_end;
		char *a = g_strstrip(parts[0]), *b = g_strstrip(parts[1]);
		double lat = g_ascii_strtod(a, &lat_end), lon = g_ascii_strtod(b, &lon_end);
		if (lat_end != a && lon_end != b && !*lat_end && !*lon_end && coordinates(lat, lon)) {
			add_choice(0, "Pinned location", "", lat, lon);
			atom_label_text_set(page->editor_status, "Choose Pinned location to save these coordinates");
			return;
		}
	}
	g_autofree char *encoded = g_uri_escape_string(text, NULL, false);
	g_autofree char *url = g_strdup_printf("https://geocoding-api.open-meteo.com/v1/search"
		"?name=%s&count=5&language=en&format=json", encoded);
	bool pending = curl(SEARCH, url, 5, SEARCH_LIMIT);
	atom_label_text_set(page->editor_status, pending ? "Searching…" :
		offline ? "Location search is offline" : "Location search failed");
}

static void show_editor(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	if (!page->editing) {
		page->editing = true;
		atom_visible_set(page->editor, true);
		atom_entry_text_set(page->entry, place.name ? place.name : "");
	}
	atom_label_text_set(page->editor_status, own_place ?
		"This place is set for tides only" : "Tides follow the weather location");
	atom_focus(page->entry);
}

static void hide_editor(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	if (!page) return;
	search_changed(NULL, NULL);
	page->editing = false;
	atom_visible_set(page->editor, false);
	atom_focus(page->edit);
}

static void units_button(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	if (place.set)
		save_place(place.name, place.lat, place.lon, !place.feet, place.region);
}

static void refresh_button(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	tides_refresh();
}

static void notice_button(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	tides_notify();
}

static void panel_destroyed(atom_widget *widget, void *arg)
{
	(void)widget;
	(void)arg;
	g_clear_pointer(&page, g_free);
	cancel(SEARCH);
	reset_choices();
}

bool tides_panel(atom_widget *parent)
{
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root || atom_on(root, ATOM_DESTROY, panel_destroyed, NULL) != 0) {
		atom_del(root);
		return false;
	}
	page = g_new0(struct panel, 1);
	atom_expand(root, 1, 1);
	page->title = atom_label_add(root, "");
	atom_style(page->title, "heading");
	atom_label_wrap_set(page->title, true);
	atom_widget *actions = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(actions, 0);
	page->edit = button(actions, "Location", show_editor, NULL);
	page->units = button(actions, "Units: meters", units_button, NULL);
	button(actions, "Refresh", refresh_button, NULL);
	button(actions, "Notify", notice_button, NULL);
	page->editor = atom_box_add(root, ATOM_VERTICAL);
	atom_box_padding_set(page->editor, 0);
	page->entry = atom_entry_add(page->editor);
	atom_entry_placeholder_set(page->entry, "Beach, harbor or town, or latitude, longitude");
	page->editor_status = atom_label_add(page->editor, "");
	atom_label_wrap_set(page->editor_status, true);
	page->choices = atom_box_add(page->editor, ATOM_VERTICAL);
	atom_box_padding_set(page->choices, 0);
	atom_widget *edit_actions = atom_box_add(page->editor, ATOM_HORIZONTAL);
	atom_box_padding_set(edit_actions, 0);
	button(edit_actions, "Search", search, NULL);
	button(edit_actions, "Follow weather", follow_button, NULL);
	button(edit_actions, "Cancel", hide_editor, NULL);
	atom_on(page->entry, ATOM_CHANGED, search_changed, NULL);
	atom_on(page->entry, ATOM_ACTIVATED, search, NULL);
	atom_visible_set(page->editor, false);
	atom_scope_key(page->editor, 0, ATOM_KEY_ESC, hide_editor, NULL);
	page->readout = atom_label_add(root, "");
	atom_label_wrap_set(page->readout, true);
	page->canvas = atom_canvas_add(root, draw_curve, NULL);
	atom_min_size(page->canvas, 280, 136);
	atom_expand(page->canvas, 1, 0);
	atom_canvas_input_set(page->canvas, curve_input, NULL);
	page->day = atom_label_add(root, "Today");
	atom_style(page->day, "small");
	page->rows = atom_box_add(root, ATOM_VERTICAL);
	page->status = atom_label_add(root, "");
	atom_label_wrap_set(page->status, true);
	reload_location(true);
	render_panel();
	atom_focus(page->edit);
	return true;
}

const char *tides_label(void) { return label ? label : WAVE; }
const char *tides_tooltip(void) { return tooltip ? tooltip : "Tides"; }

void tides_update(json_object *settings, bool active)
{
	(void)settings; /* the stock widget's only setting is its number font */
	if (!active && enabled) cancel(REPORT);
	bool newly = active && !enabled;
	enabled = active;
	if (!enabled) return;
	reload_location(newly);
	tick();
	gint64 minute = g_get_real_time() / (60 * G_USEC_PER_SEC);
	if (display_minute != minute) {
		display_minute = minute;
		publish();
	}
}

void tides_start(void (*changed)(void))
{
	changed_cb = changed;
	loop = tam_loop_new();
	offline = !g_strcmp0(g_getenv("TAMLINUX_TIDES_OFFLINE"), "1");
	label = g_strdup(WAVE);
	tides_path = tam_xdg_path(TAM_XDG_STATE, "settings", "tides.json", false);
	weather_path = tam_xdg_path(TAM_XDG_STATE, "settings", "weather.json", false);
	stock_cache = tam_xdg_path(TAM_XDG_CACHE, "tides", NULL, false);
	g_autofree char *base = tam_xdg_base(TAM_XDG_CACHE);
	if (base) native_cache = g_build_filename(base, TIDES_ID, NULL);
	publish();
}

void tides_stop(void)
{
	for (int i = 0; i < REQUEST_COUNT; i++) cancel(i);
	if (pump_timer) atom_loop_timer_cancel(atom_main_loop(), pump_timer);
	pump_timer = 0;
	if (loop) tam_loop_free(loop);
	loop = NULL;
	clear_report();
	place_clear(&place);
	for (size_t i = 0; i < G_N_ELEMENTS(choices); i++) place_clear(&choices[i]);
	g_clear_pointer(&query, g_free);
	g_clear_pointer(&tides_path, g_free);
	g_clear_pointer(&weather_path, g_free);
	g_clear_pointer(&native_cache, g_free);
	g_clear_pointer(&stock_cache, g_free);
	g_clear_pointer(&label, g_free);
	g_clear_pointer(&summary, g_free);
	g_clear_pointer(&tooltip, g_free);
}

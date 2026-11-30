/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "clock-widget.h"
#include "clock-private.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <langinfo.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <tam.h>

#define CLOCK_ID "fred.clock"
enum { CACHE_LIMIT = 4 * 1024 * 1024 };

static const char *const formats[] = {
	"dddd HH:mm", "dddd h:mm AP", "HH:mm", "h:mm AP",
	"ddd d MMM HH:mm", "ddd d MMM h:mm AP",
	"d MMMM 'W'ww yyyy", "yyyy-MM-dd HH:mm"
};

static const char *pattern(json_object *entry, const char *key, const char *fallback)
{
	const char *value = string(entry, key, fallback);
	return *value && g_utf8_strlen(value, -1) <= 512 ? value : fallback;
}

const char *clock_next_format(json_object *entry)
{
	const char *active = pattern(entry, "format", formats[0]);
	const char *alt = pattern(entry, "formatAlt", formats[6]);
	const char *ring[G_N_ELEMENTS(formats) + 2];
	memcpy(ring, formats, sizeof(formats));
	size_t count = G_N_ELEMENTS(formats);
	bool known = false;
	for (size_t i = 0; i < count; i++)
		known |= !strcmp(formats[i], alt);
	if (!known)
		ring[count++] = alt;
	for (size_t i = 0; i < count; i++)
		if (!strcmp(ring[i], active))
			return i + 1 < count ? ring[i + 1] : formats[0];
	return formats[0];
}

static const char *const months[] = {
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December"
};

static bool has_meridiem(const char *s)
{
	bool quoted = false;
	for (; *s; s++) {
		if (*s == '\'')
			quoted = !quoted;
		else if (!quoted && strchr("Aa", *s))
			return true;
	}
	return false;
}

char *clock_format(GDateTime *date, const char *pattern_text)
{
	GString *out = g_string_new(NULL);
	bool quoted = false, meridiem = has_meridiem(pattern_text);
	int hour = g_date_time_get_hour(date);
	for (const char *s = pattern_text; *s;) {
		const char *start = s++;
		if (*start == '\'') {
			if (*s == '\'') {
				g_string_append_c(out, *s++);
			} else {
				quoted = !quoted;
			}
			continue;
		}
		/* The stock widget substitutes ISO weeks before Qt formats the label. */
		if (*start == 'w' && *s == 'w') {
			g_string_append_printf(out, "%02d", g_date_time_get_week_of_year(date));
			s++;
			continue;
		}
		if (quoted || !strchr("dMyHhmszAat", *start)) {
			g_string_append_c(out, *start);
			continue;
		}
		if (*start == 'A' || *start == 'a') {
			if ((*start == 'A' && *s == 'P') || (*start == 'a' && *s == 'p'))
				s++;
			g_string_append(out, *start == 'A' ? (hour < 12 ? "AM" : "PM") :
				(hour < 12 ? "am" : "pm"));
			continue;
		}
		unsigned limit = strchr("dMyt", *start) ? 4 : *start == 'z' ? 3 : 2;
		while (*s == *start && (unsigned)(s - start) < limit)
			s++;
		int width = (int)(s - start);
		int number = 0;
		switch (*start) {
		case 'd':
			if (width >= 3) {
				const char *day = weekdays[g_date_time_get_day_of_week(date) - 1];
				g_string_append_len(out, day, width == 3 ? 3 : (gssize)strlen(day));
				continue;
			}
			number = g_date_time_get_day_of_month(date);
			break;
		case 'M':
			number = g_date_time_get_month(date);
			if (width >= 3) {
				const char *month = months[number - 1];
				g_string_append_len(out, month, width == 3 ? 3 : (gssize)strlen(month));
				continue;
			}
			break;
		case 'y':
			if (width & 1) {
				width--;
				s--;
				if (width == 0) {
					s++;
					g_string_append_c(out, 'y');
					continue;
				}
			}
			number = g_date_time_get_year(date);
			if (width == 2)
				number %= 100;
			break;
		case 'h':
			number = meridiem ? (hour + 11) % 12 + 1 : hour;
			break;
		case 'H': number = hour; break;
		case 'm': number = g_date_time_get_minute(date); break;
		case 's': number = g_date_time_get_second(date); break;
		case 'z':
			number = g_date_time_get_microsecond(date) / 1000;
			if (width != 3) {
				s = start + 1;
				char fraction[4];
				g_snprintf(fraction, sizeof(fraction), "%03d", number);
				for (int i = 2; i > 0 && fraction[i] == '0'; i--)
					fraction[i] = 0;
				g_string_append(out, fraction);
				continue;
			}
			break;
		case 't': {
			const char *zone_format = width == 1 ? "%Z" : width == 2 ? "%z" : "%:z";
			g_autofree char *zone = width == 4 ?
				g_strdup(g_time_zone_get_identifier(g_date_time_get_timezone(date))) :
				g_date_time_format(date, zone_format);
			g_string_append(out, zone ? zone : "");
			continue;
		}
		}
		g_string_append_printf(out, "%0*d", width, number);
	}
	return g_string_free(out, false);
}

char *clock_countdown(json_object *events, time_t now, int minutes)
{
	if (minutes <= 0)
		return g_strdup("");
	json_object *candidate = NULL;
	int64_t nearest = (int64_t)minutes + 1;
	for (size_t i = 0; i < event_count(events); i++) {
		json_object *ev = json_object_array_get_idx(events, i);
		json_object *start = member(ev, "startTs"), *end = member(ev, "endTs");
		if (json_object_get_boolean(member(ev, "allDay")) ||
		    !json_object_is_type(start, json_type_int) ||
		    !json_object_is_type(end, json_type_int))
			continue;
		int64_t from = json_object_get_int64(start), until = json_object_get_int64(end);
		if (from <= now && now < until) {
			candidate = ev;
			nearest = 0;
			break;
		}
		if (from > now) {
			uint64_t delta = ((uint64_t)from - (uint64_t)now) / 60;
			if (delta < (uint64_t)nearest) {
				nearest = (int64_t)delta;
				candidate = ev;
			}
		}
	}
	if (!candidate)
		return g_strdup("");
	const char *summary = string(candidate, "summary", "Event");
	if (!*summary)
		summary = "Event";
	return nearest ? g_strdup_printf("%s in %" G_GINT64_FORMAT "m", summary, (gint64)nearest) :
		g_strdup_printf("%s now", summary);
}

json_object *clock_read_cache(const char *dir)
{
	int dfd = dir ? open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
	if (dfd < 0)
		return NULL;
	struct stat st;
	int fd = -1;
	if (fstat(dfd, &st) == 0 && st.st_uid == getuid() && !(st.st_mode & 077))
		fd = openat(dfd, "events.json", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	close(dfd);
	if (fd < 0)
		return NULL;
	size_t len = 0;
	g_autofree char *bytes = NULL;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
	    !(st.st_mode & 077) && st.st_size <= CACHE_LIMIT)
		bytes = tam_fd_read_all(fd, CACHE_LIMIT, &len);
	close(fd);
	if (!bytes || memchr(bytes, 0, len))
		return NULL;
	json_tokener *parser = json_tokener_new();
	if (!parser)
		return NULL;
	json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
	json_object *doc = json_tokener_parse_ex(parser, bytes, (int)len + 1);
	if (json_tokener_get_error(parser) != json_tokener_success ||
	    !json_object_is_type(member(doc, "events"), json_type_array)) {
		json_object_put(doc);
		doc = NULL;
	}
	json_tokener_free(parser);
	return doc;
}

bool clock_save_settings(const char *path, json_object *doc, json_object *values)
{
	json_object *next = NULL;
	if (!json_object_is_type(values, json_type_object) ||
	    (doc ? json_object_deep_copy(doc, &next, NULL) != 0 : !(next = json_object_new_object())))
		return false;
	json_object *entries = member(next, "entries");
	if (!json_object_is_type(entries, json_type_object)) {
		json_object_object_add(next, "version", json_object_new_int(1));
		entries = json_object_new_object();
		json_object_object_add(next, "entries", entries);
	}
	json_object *entry = member(entries, CLOCK_ID);
	if (!json_object_is_type(entry, json_type_object)) {
		entry = json_object_new_object();
		json_object_object_add(entries, CLOCK_ID, entry);
		json_object_object_add(entry, "id", json_object_new_string(CLOCK_ID));
	}
	json_object_object_foreach(values, key, value) {
		if (!strcmp(key, "id"))
			continue;
		json_object_object_add(entry, key, json_object_get(value));
	}
	g_autofree char *bytes = g_strconcat(json_object_to_json_string_ext(next,
		JSON_C_TO_STRING_PRETTY), "\n", NULL);
	json_object_put(next);
	return tam_fs_write_atomic(path, bytes, strlen(bytes), TAM_FS_KEEP_MODE, 0600) >= 0;
}

bool clock_save_format(const char *path, json_object *doc, const char *format)
{
	json_object *values = json_object_new_object();
	json_object_object_add(values, "format", json_object_new_string(format));
	bool saved = clock_save_settings(path, doc, values);
	json_object_put(values);
	return saved;
}

/* A setting as Model.js sees it: String(value), trimmed. */
struct file_state {
	struct stat stat;
	bool present;
};

static char *cache_dir, *cache_path, *feeds, *local_ics, *label, *tooltip;
static struct file_state cache_state, feed_state, local_state;
static json_object *cache;
static tam_loop_t *loop;
static tam_exec_proc_t *fetch;
static gint64 last_fetch;
static bool fetch_pending;
static int process_timer;
static unsigned jobs;
static bool pump_processes(void *unused);

static bool changed(const char *path, struct file_state *old)
{
	struct file_state current = {0};
	current.present = path && lstat(path, &current.stat) == 0;
	const struct stat *a = &old->stat, *b = &current.stat;
	bool dirty = old->present != current.present || (current.present &&
		(a->st_dev != b->st_dev || a->st_ino != b->st_ino || a->st_size != b->st_size ||
		 a->st_mtim.tv_sec != b->st_mtim.tv_sec || a->st_mtim.tv_nsec != b->st_mtim.tv_nsec ||
		 a->st_ctim.tv_sec != b->st_ctim.tv_sec || a->st_ctim.tv_nsec != b->st_ctim.tv_nsec));
	*old = current;
	return dirty;
}

char **clock_closed_environment(const char *const keys[])
{
	GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(argv, g_strdup("/usr/bin/env"));
	g_ptr_array_add(argv, g_strdup("-i"));
	g_ptr_array_add(argv, g_strdup("PATH=/usr/bin"));
	for (size_t i = 0; keys[i]; i++) {
		const char *value = g_getenv(keys[i]);
		if (value && *value)
			g_ptr_array_add(argv, g_strdup_printf("%s=%s", keys[i], value));
	}
	g_ptr_array_add(argv, NULL);
	return (char **)g_ptr_array_free(argv, false);
}

tam_exec_proc_t *clock_run(const char *const env_keys[], const char *const args[],
	int deadline, tam_exec_done_fn done, void *data)
{
	g_auto(GStrv) env = clock_closed_environment(env_keys);
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	for (size_t i = 0; args[i]; i++)
		g_ptr_array_add(argv, (void *)args[i]);
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = deadline, .max_output = 65536 };
	tam_exec_proc_t *job = loop ?
		tam_exec_start(loop, (const char *const *)argv->pdata, &opts, done, data) : NULL;
	g_ptr_array_unref(argv);
	if (job) {
		jobs++;
		if (!process_timer)
			process_timer = atom_loop_timer(atom_main_loop(), 50, pump_processes, NULL);
		if (process_timer <= 0) {
			tam_exec_finish(job);
			jobs--;
			process_timer = 0;
			return NULL;
		}
	}
	return job;
}

void clock_finish_job(tam_exec_proc_t **job)
{
	if (*job) {
		tam_exec_finish(*job);
		*job = NULL;
		jobs--;
	}
}

static void fetch_done(tam_exec_result_t *result, void *data)
{
	(void)result;
	(void)data;
	clock_finish_job(&fetch);
}

char *clock_plugin_helper(const char *name)
{
	const char *root = g_getenv("TAMLINUX_PLUGINS_DIR");
	if (!root || !*root)
		root = "/usr/lib/tamlinux/current/share/tamlinux/plugins";
	if (!g_path_is_absolute(root))
		return NULL;
	char *path = g_build_filename(root, CLOCK_ID, name, NULL);
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		g_free(path);
		return NULL;
	}
	return path;
}

char *clock_tam_helper(const char *command)
{
	const char *bin = g_getenv("TAMLINUX_BIN");
	if (bin && *bin)
		return g_path_is_absolute(bin) ? g_build_filename(bin, command, NULL) : NULL;
	return g_build_filename(g_get_home_dir(), ".local", "bin", command, NULL);
}

bool clock_offline(void)
{
	return !g_strcmp0(g_getenv("TAMLINUX_CLOCK_OFFLINE"), "1");
}

static void request_fetch(void)
{
	if (fetch || !fetch_pending)
		return;
	fetch_pending = false;
	last_fetch = g_get_monotonic_time();
	if (clock_offline())
		return;
	g_autofree char *helper = clock_plugin_helper("fetch-events.py");
	if (!helper)
		return;
	const char *const keys[] = { "HOME", "TZ", "LANG", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", NULL };
	const char *const args[] = { "/usr/bin/python3", helper, NULL };
	fetch = clock_run(keys, args, 60000, fetch_done, NULL);
}

static bool pump_processes(void *unused)
{
	(void)unused;
	tam_loop_iterate(loop, 0);
	if (!jobs) {
		process_timer = 0;
		return false;
	}
	return true;
}

void clock_start(void)
{
	cache_dir = tam_xdg_path(TAM_XDG_CACHE, "clock", NULL, false);
	cache_path = cache_dir ? g_build_filename(cache_dir, "events.json", NULL) : NULL;
	feeds = tam_xdg_path(TAM_XDG_CONFIG, "clock", "calendars.json", false);
	local_ics = tam_xdg_path(TAM_XDG_CONFIG, "clock", "local.ics", false);
	loop = tam_loop_new();
	fetch_pending = true;
}

struct timezone_picker;
static struct timezone_picker *open_timezone;

static void stop_timezone_picker(void);

void clock_stop(void)
{
	if (process_timer > 0) {
		atom_loop_timer_cancel(atom_main_loop(), process_timer);
		process_timer = 0;
	}
	stop_timezone_picker();
	clock_finish_job(&fetch);
	calendar_stop();
	g_clear_pointer(&loop, tam_loop_free);
	jobs = 0;
	fetch_pending = false;
	g_clear_pointer(&cache, json_object_put);
	g_clear_pointer(&cache_dir, free);
	g_clear_pointer(&cache_path, g_free);
	g_clear_pointer(&feeds, free);
	g_clear_pointer(&local_ics, free);
	g_clear_pointer(&label, g_free);
	g_clear_pointer(&tooltip, g_free);
}

json_object *clock_cached_events(void)
{
	return member(cache, "events");
}

const char *clock_local_ics(void)
{
	return local_ics;
}

void clock_refetch_agenda(void)
{
	fetch_pending = true;
	request_fetch();
}

void clock_refresh_on_open(void)
{
	int64_t updated = json_object_get_int64(member(cache, "updatedAt"));
	time_t now = time(NULL);
	if (!fetch && (!updated || updated < now - 300)) {
		fetch_pending = true;
		request_fetch();
	}
}

bool clock_update(json_object *entry, bool enabled)
{
	bool feeds_changed = changed(feeds, &feed_state);
	bool local_changed = changed(local_ics, &local_state);
	fetch_pending |= feeds_changed || local_changed ||
		g_get_monotonic_time() - last_fetch >= 900 * G_USEC_PER_SEC;
	if (!enabled) {
		clock_finish_job(&fetch);
		return false;
	}
	request_fetch();
	if (changed(cache_path, &cache_state)) {
		json_object_put(cache);
		cache = clock_read_cache(cache_dir);
		calendar_refresh();
	}
	tzset();
	g_autoptr(GDateTime) date = g_date_time_new_now_local();
	if (!date)
		return false;
	json_object *badge_setting = member(entry, "badgeMinutes");
	int minutes = badge_setting ? json_object_get_int(badge_setting) : 60;
	g_autofree char *text = clock_format(date, pattern(entry, "format", formats[0]));
	g_autofree char *badge = clock_countdown(member(cache, "events"),
		g_date_time_to_unix(date), minutes);
	g_autofree char *next = *badge ? g_strconcat(text, " • ", badge, NULL) : g_strdup(text);
	g_autofree char *hint = *badge ? g_strconcat(badge, "\n\nfred.clock v2.1.0", NULL) :
		g_strdup("fred.clock v2.1.0");
	if (!g_strcmp0(label, next) && !g_strcmp0(tooltip, hint))
		return false;
	g_free(label);
	g_free(tooltip);
	label = g_steal_pointer(&next);
	tooltip = g_steal_pointer(&hint);
	return true;
}

const char *clock_label(void) { return label ? label : ""; }
const char *clock_tooltip(void) { return tooltip ? tooltip : ""; }

struct timezone_picker {
	atom_widget *search, *list, *apply, *status;
	GPtrArray *zones, *filtered;
	tam_exec_proc_t *job;
};

static void stop_timezone_picker(void)
{
	if (open_timezone)
		clock_finish_job(&open_timezone->job);
}

static void destroy_timezone(atom_widget *widget, void *data)
{
	(void)widget;
	struct timezone_picker *picker = data;
	if (open_timezone == picker)
		open_timezone = NULL;
	clock_finish_job(&picker->job);
	g_ptr_array_unref(picker->zones);
	g_ptr_array_unref(picker->filtered);
	g_free(picker);
}

static void filter_zones(atom_widget *widget, void *data)
{
	struct timezone_picker *picker = data;
	g_autofree char *query = g_ascii_strdown(atom_entry_text_get(widget), -1);
	g_ptr_array_set_size(picker->filtered, 0);
	for (size_t i = 0; i < picker->zones->len; i++) {
		const char *name = g_ptr_array_index(picker->zones, i);
		g_autofree char *folded = g_ascii_strdown(name, -1);
		if (strstr(folded, query))
			g_ptr_array_add(picker->filtered, (void *)name);
	}
	atom_list_count_set(picker->list, picker->filtered->len);
	if (picker->filtered->len)
		atom_list_selected_set(picker->list, 0);
	atom_disabled_set(picker->apply, !picker->filtered->len || picker->job);
}

static void build_zone(atom_widget *row, void *unused)
{
	(void)unused;
	atom_data_set(row, atom_label_add(row, ""));
}

static void fill_zone(atom_widget *row, size_t index, void *data)
{
	struct timezone_picker *picker = data;
	atom_label_text_set(atom_data_get(row), g_ptr_array_index(picker->filtered, index));
}

static bool zone_valid(const char *name)
{
	if (!*name || !g_ascii_isalnum(*name) || strlen(name) > 128)
		return false;
	for (const char *p = name; *p; p++)
		if (!g_ascii_isalnum(*p) && !strchr("/_+-", *p))
			return false;
	return true;
}

static const char *timezone_command(void)
{
	/* Previews can exercise the picker without changing the host zone. */
	const char *fixture = g_getenv("TAM_DOCK_TEST_TIMEZONE");
	if (fixture && g_path_is_absolute(fixture))
		return fixture;
	if (clock_offline())
		return NULL;
	return "/usr/bin/timedatectl";
}

static const char *const timezone_env[] = {
	"HOME", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS", "LANG", NULL
};

static void timezone_set_done(tam_exec_result_t *result, void *data)
{
	struct timezone_picker *picker = data;
	clock_finish_job(&picker->job);
	bool ok = result->exit_code == 0;
	atom_label_text_set(picker->status, ok ? "Timezone updated" : "Could not set timezone");
	atom_disabled_set(picker->apply, !picker->filtered->len);
	if (ok)
		fetch_pending = true;
}

static void apply_zone(atom_widget *widget, void *data)
{
	(void)widget;
	struct timezone_picker *picker = data;
	size_t index = atom_list_selected_get(picker->list);
	const char *command = timezone_command();
	if (picker->job || index >= picker->filtered->len || !command)
		return;
	const char *args[] = { command, "set-timezone", g_ptr_array_index(picker->filtered, index), NULL };
	picker->job = clock_run(timezone_env, args, 60000, timezone_set_done, picker);
	atom_label_text_set(picker->status, picker->job ? "Setting timezone…" : "Could not set timezone");
	atom_disabled_set(picker->apply, picker->job != NULL);
}

static void timezone_list_done(tam_exec_result_t *result, void *data)
{
	struct timezone_picker *picker = data;
	clock_finish_job(&picker->job);
	if (result->exit_code == 0 && result->stdout_buf &&
	    !memchr(result->stdout_buf, 0, result->stdout_len)) {
		g_auto(GStrv) lines = g_strsplit(result->stdout_buf, "\n", -1);
		for (size_t i = 0; lines[i] && picker->zones->len < 1024; i++)
			if (zone_valid(lines[i]))
				g_ptr_array_add(picker->zones, g_strdup(lines[i]));
	}
	atom_label_text_set(picker->status, picker->zones->len ? "" : "Timezones unavailable");
	filter_zones(picker->search, picker);
}

bool clock_timezone(atom_widget *parent)
{
	struct timezone_picker *picker = g_new0(struct timezone_picker, 1);
	picker->zones = g_ptr_array_new_with_free_func(g_free);
	picker->filtered = g_ptr_array_new();
	if (atom_on(parent, ATOM_DESTROY, destroy_timezone, picker) != 0) {
		destroy_timezone(NULL, picker);
		return false;
	}
	open_timezone = picker;
	picker->search = atom_entry_add(parent);
	picker->list = atom_list_add(parent, 28, build_zone, fill_zone, picker);
	picker->status = atom_label_add(parent, "Loading timezones…");
	picker->apply = button_add(parent, "Set timezone", apply_zone, picker);
	if (!picker->search || !picker->list || !picker->status || !picker->apply ||
	    atom_on(picker->search, ATOM_CHANGED, filter_zones, picker) != 0)
		return false;
	atom_expand(picker->list, 1, 1);
	atom_entry_placeholder_set(picker->search, "Search timezones");
	atom_disabled_set(picker->apply, true);
	atom_focus(picker->search);
	const char *command = timezone_command();
	if (command) {
		const char *args[] = { command, "list-timezones", NULL };
		picker->job = clock_run(timezone_env, args, 5000, timezone_list_done, picker);
	}
	if (!picker->job)
		atom_label_text_set(picker->status, "Timezones unavailable");
	return true;
}

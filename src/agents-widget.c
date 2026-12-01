/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "agents-widget.h"
#include "dock-util.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <tam.h>

#define AGENTS_VERSION "2.0.6"

enum {
	JSON_LIMIT = 262144,
	OUTPUT_LIMIT = 65536,
	UPDATE_TIMEOUT_MS = 60000,
	RETRY_DELAY_MS = 30000,
	PANEL_TICK_MS = 30000,
	DEFAULT_REFRESH_SEC = 900,
	MIN_REFRESH_SEC = 30,
	MAX_MODEL_ROWS = 4
};

enum update_kind { UPDATE_NONE = 0, UPDATE_LIMITS, UPDATE_NORMAL, UPDATE_FORCE };

struct limit_window {
	char *title;
	double percent;
	char *reset_at;
	gint64 reset_ms;
};

struct balance_info {
	bool present;
	bool estimated;
	double remaining;
	double funded;
	double spent;
	char currency[16];
};

struct day_row {
	char date[16];
	gint64 count;
};

struct model_row {
	char *name;
	gint64 total;
	gint64 input;
	gint64 output;
	gint64 cache_read;
	gint64 cache_write;
};

struct provider {
	char *id;
	char *name;
	char *tier_label;
	char *usage_status;
	char *auth_help;
	char *limits_updated_at;
	bool ready;
	bool limits_stale;
	bool has_local_stats;
	bool has_prompt_stats;
	bool tokens_available;
	bool sync_enabled;
	int sync_device_count;
	gint64 today_prompts;
	gint64 today_sessions;
	gint64 today_total_tokens;
	gint64 total_prompts;
	gint64 total_sessions;
	gint64 active_days;
	struct balance_info balance;
	GArray *limits;
	GArray *recent_days;
	GArray *models;
};

struct local_record {
	char *id;
	struct stat stamp;
	json_object *doc;
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	void (*close_cb)(void);
	int tick_timer;
};

struct meter_spec {
	double ratio;
	bool alarming;
	bool bright;
};

static void (*changed_cb)(void);
static tam_loop_t *loop;
static tam_exec_proc_t *update_job;
static int pump_timer, retry_timer;
static enum update_kind pending_update;
static bool enabled, offline;
static int refresh_interval_sec = DEFAULT_REFRESH_SEC;
static gint64 next_refresh_us;

static char *usage_dir;
static char *selected_id;
static char *tooltip;
static GPtrArray *local_records;
static GPtrArray *providers;
static GHashTable *disabled_providers;

static bool sync_enabled_cfg;
static char *sync_dir_cfg;
static char *sync_file_cfg;
static char *sync_device_cfg;
static char *sync_status;
static json_object *aggregate_data;
static bool sync_dirty;

static struct panel_view *open_panel;

static gint64 now_ms(void)
{
	return g_get_real_time() / 1000;
}

static gint64 json_i64(json_object *obj, const char *key)
{
	double v = dock_json_num(obj, key, 0.0);
	return isfinite(v) ? (gint64)llround(v) : 0;
}

static bool json_flag(json_object *obj, const char *key, bool fallback)
{
	json_object *v = dock_json_member(obj, key);
	return json_object_is_type(v, json_type_boolean) ? json_object_get_boolean(v) : fallback;
}

static void put_json(void *ptr)
{
	json_object_put(ptr);
}

static gint64 parse_iso_ms(const char *iso)
{
	if (!iso || !*iso)
		return -1;
	g_autoptr(GDateTime) dt = g_date_time_new_from_iso8601(iso, NULL);
	if (!dt)
		return -1;
	return g_date_time_to_unix(dt) * 1000 + g_date_time_get_microsecond(dt) / 1000;
}

/* ---------------- Pure formatting helpers (unit-tested) ---------------- */

static char *format_token_count(gint64 n)
{
	if (n >= 1000000000LL)
		return g_strdup_printf("%.1fB", (double)n / 1e9);
	if (n >= 1000000LL)
		return g_strdup_printf("%.1fM", (double)n / 1e6);
	if (n >= 1000LL)
		return g_strdup_printf("%.1fK", (double)n / 1e3);
	return g_strdup_printf("%" G_GINT64_FORMAT, n < 0 ? 0 : n);
}

static char *friendly_model_name(const char *id)
{
	if (!id || !*id)
		return g_strdup("Unknown");
	const char *start = g_str_has_prefix(id, "claude-") ? id + 7 : id;
	size_t len = strlen(start);
	if (len > 9 && start[len - 9] == '-') {
		bool digits = true;
		for (size_t i = len - 8; i < len; i++)
			digits &= g_ascii_isdigit(start[i]) != 0;
		if (digits)
			len -= 9;
	}
	g_autofree char *trimmed = g_strndup(start, len);
	g_auto(GStrv) parts = g_strsplit(trimmed, "-", -1);
	GString *out = g_string_new(NULL);
	GString *ver = g_string_new(NULL);
	for (size_t i = 0; parts[i]; i++) {
		const char *p = parts[i];
		if (!*p)
			continue;
		if (g_ascii_isdigit(p[0])) {
			if (ver->len)
				g_string_append_c(ver, '.');
			g_string_append(ver, p);
			continue;
		}
		if (ver->len) {
			if (out->len)
				g_string_append_c(out, ' ');
			g_string_append(out, ver->str);
			g_string_truncate(ver, 0);
		}
		if (out->len)
			g_string_append_c(out, ' ');
		if (!strcmp(p, "gpt")) {
			g_string_append(out, "GPT");
		} else if (!strcmp(p, "deepseek")) {
			g_string_append(out, "DeepSeek");
		} else {
			g_string_append_c(out, (char)g_ascii_toupper(p[0]));
			g_string_append(out, p + 1);
		}
	}
	if (ver->len) {
		if (out->len)
			g_string_append_c(out, ' ');
		g_string_append(out, ver->str);
	}
	g_string_free(ver, true);
	if (!out->len) {
		g_string_free(out, true);
		return g_strdup("Unknown");
	}
	return g_string_free(out, false);
}

static bool window_is_long(const char *lower)
{
	return strstr(lower, "week") || strstr(lower, "7-day") || strstr(lower, "seven") ||
		strstr(lower, "month") || strstr(lower, "30-day");
}

static bool has_duration_token(const char *lower)
{
	return g_regex_match_simple("[0-9]+\\s*-?\\s*(h(our)?|m(in(ute)?s?)?)\\b", lower, 0, 0);
}

static char *window_title(const char *label, const char *explicit_title)
{
	if (explicit_title && *explicit_title)
		return g_strdup(explicit_title);
	g_autofree char *lower = g_ascii_strdown(label ? label : "", -1);
	if (strstr(lower, "month"))
		return g_strdup("Monthly");
	if (window_is_long(lower))
		return g_strdup("Weekly");
	if (strstr(lower, "session") || has_duration_token(lower))
		return g_strdup("Session");
	const char *paren = label ? strchr(label, '(') : NULL;
	g_autofree char *plain = paren ? g_strndup(label, (size_t)(paren - label)) :
		g_strdup(label ? label : "");
	g_strstrip(plain);
	return *plain ? g_steal_pointer(&plain) : g_strdup("Limit");
}

static char *format_timestamp(const char *iso)
{
	if (!iso || !*iso)
		return g_strdup("");
	g_autoptr(GDateTime) utc = g_date_time_new_from_iso8601(iso, NULL);
	if (!utc)
		return g_strdup("");
	g_autoptr(GDateTime) local = g_date_time_to_local(utc);
	if (!local)
		return g_strdup("");
	return g_date_time_format(local, "%Y-%m-%d %H:%M");
}

static char *reset_line(const char *reset_at, gint64 reset_ms, gint64 current_ms)
{
	if (!reset_at || !*reset_at || reset_ms <= current_ms)
		return g_strdup("");
	gint64 total_min = (reset_ms - current_ms) / 60000;
	gint64 days = total_min / 1440;
	gint64 hours = (total_min % 1440) / 60;
	gint64 minutes = MAX(1, total_min % 60);
	g_autofree char *stamp = format_timestamp(reset_at);
	if (days > 0)
		return g_strdup_printf("Resets in %" G_GINT64_FORMAT "d %" G_GINT64_FORMAT "h %" G_GINT64_FORMAT "m at %s",
			days, hours, minutes, stamp);
	if (hours > 0)
		return g_strdup_printf("Resets in %" G_GINT64_FORMAT "h %" G_GINT64_FORMAT "m at %s",
			hours, minutes, stamp);
	return g_strdup_printf("Resets in %" G_GINT64_FORMAT "m at %s", minutes, stamp);
}

static char *format_money(double value, const char *currency)
{
	if (!isfinite(value))
		value = 0.0;
	g_autofree char *code = g_ascii_strup(currency && *currency ? currency : "USD", -1);
	if (!strcmp(code, "USD"))
		return g_strdup_printf("$%.2f", value);
	if (!strcmp(code, "EUR"))
		return g_strdup_printf("\xe2\x82\xac%.2f", value);
	if (!strcmp(code, "GBP"))
		return g_strdup_printf("\xc2\xa3%.2f", value);
	return g_strdup_printf("%s %.2f", code, value);
}

static char *today_date_str(gint64 current_ms)
{
	g_autoptr(GDateTime) local = g_date_time_new_from_unix_local(current_ms / 1000);
	return local ? g_date_time_format(local, "%Y-%m-%d") : g_strdup("");
}

static void day_label_and_tooltip(const struct provider *p, const struct day_row *day,
	bool is_today, char *short_out, size_t short_sz, char **tip_out)
{
	static const char *const wdays[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
	int y = 0, m = 0, d = 0;
	g_autofree char *date_label = NULL;
	if (sscanf(day->date, "%d-%d-%d", &y, &m, &d) == 3) {
		g_autoptr(GDateTime) dt = g_date_time_new_local(y, m, d, 0, 0, 0);
		if (dt) {
			int dow = g_date_time_get_day_of_week(dt);
			const char *wn = (dow >= 1 && dow <= 7) ? wdays[dow - 1] : day->date;
			g_strlcpy(short_out, is_today ? "Today" : wn, short_sz);
			date_label = g_strdup_printf("%s %d/%d", wn, m, d);
		}
	}
	if (!date_label) {
		g_strlcpy(short_out, is_today ? "Today" : day->date, short_sz);
		date_label = g_strdup(day->date);
	}
	if (!p->tokens_available) {
		if (is_today)
			*tip_out = g_strdup_printf("%s \xc2\xb7 %" G_GINT64_FORMAT " prompts \xc2\xb7 %" G_GINT64_FORMAT " sessions",
				date_label, day->count, p->today_sessions);
		else
			*tip_out = g_strdup_printf("%s \xc2\xb7 %" G_GINT64_FORMAT " prompts",
				date_label, day->count);
		return;
	}
	g_autofree char *tok = format_token_count(day->count);
	if (is_today && p->has_prompt_stats)
		*tip_out = g_strdup_printf("%s \xc2\xb7 %s tokens \xc2\xb7 %" G_GINT64_FORMAT " prompts \xc2\xb7 %" G_GINT64_FORMAT " sessions",
			date_label, tok, p->today_prompts, p->today_sessions);
	else
		*tip_out = g_strdup_printf("%s \xc2\xb7 %s tokens", date_label, tok);
}

/* ---------------- Data lifecycle ---------------- */

static void clear_limit(void *p)
{
	struct limit_window *w = p;
	g_free(w->title);
	g_free(w->reset_at);
}

static void clear_model(void *p)
{
	struct model_row *m = p;
	g_free(m->name);
}

static void free_provider(void *ptr)
{
	struct provider *p = ptr;
	g_free(p->id);
	g_free(p->name);
	g_free(p->tier_label);
	g_free(p->usage_status);
	g_free(p->auth_help);
	g_free(p->limits_updated_at);
	g_clear_pointer(&p->limits, g_array_unref);
	g_clear_pointer(&p->recent_days, g_array_unref);
	g_clear_pointer(&p->models, g_array_unref);
	g_free(p);
}

static void free_local_record(void *ptr)
{
	struct local_record *r = ptr;
	g_free(r->id);
	json_object_put(r->doc);
	g_free(r);
}

static bool provider_enabled(const char *id)
{
	return !disabled_providers || !g_hash_table_contains(disabled_providers, id);
}

static bool provider_has_data(const struct provider *p)
{
	return p->total_prompts > 0 || p->total_sessions > 0 || p->active_days > 0 ||
		p->today_prompts > 0 || p->today_sessions > 0 ||
		(p->limits && p->limits->len > 0) || p->balance.present;
}

static const struct limit_window *binding_window(const struct provider *p)
{
	if (!p || !p->limits || !p->limits->len)
		return NULL;
	const struct limit_window *best = NULL;
	for (guint i = 0; i < p->limits->len; i++) {
		const struct limit_window *w = &g_array_index(p->limits, struct limit_window, i);
		if (!best || w->percent > best->percent)
			best = w;
	}
	return best;
}

static bool provider_balance_alarming(const struct provider *p)
{
	return p && p->balance.present && p->balance.funded > 0.0 &&
		(p->balance.remaining / p->balance.funded) <= 0.1;
}

static bool provider_alarming(const struct provider *p)
{
	const struct limit_window *w = binding_window(p);
	return (w && w->percent >= 0.9) || provider_balance_alarming(p);
}

static int compare_models(const void *a, const void *b)
{
	const struct model_row *ma = a, *mb = b;
	if (mb->total != ma->total)
		return mb->total > ma->total ? 1 : -1;
	return g_strcmp0(ma->name, mb->name);
}

static struct provider *build_provider(json_object *record, json_object *synced,
	int synced_devices, gint64 current_ms)
{
	const char *id = dock_json_str(record, "id", "");
	if (!*id)
		return NULL;
	struct provider *p = g_new0(struct provider, 1);
	p->id = g_strdup(id);
	const char *name = dock_json_str(record, "name", "");
	if (!*name && synced)
		name = dock_json_str(synced, "providerName", "");
	p->name = g_strdup(*name ? name : id);
	p->ready = json_flag(record, "ready", false) || synced != NULL;
	p->tier_label = g_strdup(dock_json_str(record, "tierLabel", ""));
	p->usage_status = g_strdup(dock_json_str(record, "usageStatusText", ""));
	p->auth_help = g_strdup(dock_json_str(record, "authHelpText", ""));
	p->limits_stale = json_flag(record, "limitsStale", false);
	p->limits_updated_at = g_strdup(dock_json_str(record, "limitsUpdatedAt", ""));

	/* Limits and balance stay per-account and are never merged across devices. */
	p->limits = g_array_new(false, true, sizeof(struct limit_window));
	g_array_set_clear_func(p->limits, clear_limit);
	json_object *limits = dock_json_member(record, "limits");
	if (json_object_is_type(limits, json_type_array)) {
		size_t n = json_object_array_length(limits);
		for (size_t i = 0; i < n; i++) {
			json_object *entry = json_object_array_get_idx(limits, i);
			double pct = dock_json_num(entry, "percent", -1.0);
			const char *resets = dock_json_str(entry, "resetsAt", "");
			gint64 rms = parse_iso_ms(resets);
			if (p->limits_stale && !(rms > current_ms))
				continue;
			if (pct < 0.0)
				continue;
			struct limit_window w = {
				.title = window_title(dock_json_str(entry, "label", ""),
					dock_json_str(entry, "title", "")),
				.percent = pct,
				.reset_at = g_strdup(resets),
				.reset_ms = rms,
			};
			g_array_append_val(p->limits, w);
		}
	}

	json_object *bal = dock_json_member(record, "balance");
	if (json_object_is_type(bal, json_type_object)) {
		double rem = dock_json_num(bal, "remaining", -1.0);
		if (isfinite(rem) && rem >= 0.0) {
			double funded = dock_json_num(bal, "funded", 0.0);
			double spent = dock_json_num(bal, "spent", 0.0);
			p->balance.present = true;
			p->balance.remaining = rem;
			p->balance.funded = funded > 0.0 ? funded : 0.0;
			p->balance.spent = spent > 0.0 ? spent : 0.0;
			p->balance.estimated = json_flag(bal, "estimated", false);
			g_strlcpy(p->balance.currency, dock_json_str(bal, "currency", "USD"),
				sizeof(p->balance.currency));
		}
	}

	json_object *src = synced ? synced : record;
	p->sync_enabled = synced != NULL;
	p->sync_device_count = synced ? synced_devices : 0;
	p->has_local_stats = json_flag(src, "hasLocalStats", true);
	p->has_prompt_stats = json_flag(src, "hasPromptStats", true);
	p->tokens_available = json_flag(src, "tokensAvailable", true);
	p->today_prompts = json_i64(src, "todayPrompts");
	p->today_sessions = json_i64(src, "todaySessions");
	p->today_total_tokens = json_i64(src, "todayTotalTokens");
	p->total_prompts = json_i64(src, "totalPrompts");
	p->total_sessions = json_i64(src, "totalSessions");
	p->active_days = json_i64(src, "activeDays");

	p->recent_days = g_array_new(false, true, sizeof(struct day_row));
	json_object *days = dock_json_member(src, "recentDays");
	if (json_object_is_type(days, json_type_array)) {
		size_t n = json_object_array_length(days);
		for (size_t i = 0; i < n; i++) {
			json_object *d = json_object_array_get_idx(days, i);
			struct day_row row = {0};
			g_strlcpy(row.date, dock_json_str(d, "date", ""), sizeof(row.date));
			row.count = json_i64(d, "messageCount");
			g_array_append_val(p->recent_days, row);
		}
	}

	p->models = g_array_new(false, true, sizeof(struct model_row));
	g_array_set_clear_func(p->models, clear_model);
	json_object *usage = dock_json_member(src, "modelUsage");
	if (json_object_is_type(usage, json_type_object)) {
		json_object_object_foreach(usage, mid, bucket) {
			if (!json_object_is_type(bucket, json_type_object))
				continue;
			gint64 in = json_i64(bucket, "inputTokens");
			gint64 out = json_i64(bucket, "outputTokens");
			gint64 cr = json_i64(bucket, "cacheReadInputTokens");
			gint64 cw = json_i64(bucket, "cacheCreationInputTokens");
			struct model_row m = {
				.name = friendly_model_name(mid),
				.total = in + out + cr + cw,
				.input = in,
				.output = out,
				.cache_read = cr,
				.cache_write = cw,
			};
			g_array_append_val(p->models, m);
		}
		g_array_sort(p->models, compare_models);
		if (p->models->len > MAX_MODEL_ROWS)
			g_array_set_size(p->models, MAX_MODEL_ROWS);
	}
	return p;
}

static const struct provider *selected_provider(size_t *index_out)
{
	if (!providers || !providers->len) {
		if (index_out)
			*index_out = 0;
		return NULL;
	}
	size_t idx = 0;
	if (selected_id) {
		for (guint i = 0; i < providers->len; i++) {
			struct provider *p = g_ptr_array_index(providers, i);
			if (!strcmp(p->id, selected_id)) {
				idx = i;
				break;
			}
		}
	}
	if (index_out)
		*index_out = idx;
	return g_ptr_array_index(providers, idx);
}

static char *format_bar_hover(void)
{
	GString *out = g_string_new("AI Agent Usage");
	for (guint i = 0; providers && i < providers->len; i++) {
		const struct provider *p = g_ptr_array_index(providers, i);
		const struct limit_window *w = binding_window(p);
		if (w) {
			g_autofree char *stamp = format_timestamp(w->reset_at);
			g_string_append_printf(out, "\n%s %d%% \xc2\xb7 resets %s",
				p->name, (int)llround(w->percent * 100.0), stamp);
			if (p->limits_stale) {
				g_autofree char *known = format_timestamp(p->limits_updated_at);
				g_string_append_printf(out, " \xc2\xb7 last known %s", known);
			}
		} else {
			g_string_append_printf(out, "\n%s \xc2\xb7 unknown", p->name);
		}
	}
	g_string_append(out, "\n\nfred.agents v" AGENTS_VERSION);
	return g_string_free(out, false);
}

/* ---------------- Multi-device sync ---------------- */

static bool parse_sync_enabled(json_object *val)
{
	if (json_object_is_type(val, json_type_boolean))
		return json_object_get_boolean(val);
	if (!json_object_is_type(val, json_type_string))
		return false;
	g_autofree char *s = g_ascii_strdown(json_object_get_string(val), -1);
	g_strstrip(s);
	return !strcmp(s, "on") || !strcmp(s, "enabled") || !strcmp(s, "true") ||
		!strcmp(s, "yes") || !strcmp(s, "1");
}

static bool sync_configured(void)
{
	return sync_enabled_cfg && sync_dir_cfg && *sync_dir_cfg;
}

static char *expand_path(const char *raw)
{
	if (!raw)
		return g_strdup("");
	g_autofree char *s = g_strdup(raw);
	g_strstrip(s);
	if (!*s)
		return g_strdup("");
	const char *home = g_get_home_dir();
	if (!strcmp(s, "~"))
		return g_strdup(home);
	if (g_str_has_prefix(s, "~/"))
		return g_strconcat(home, s + 1, NULL);
	if (g_str_has_prefix(s, "$HOME/"))
		return g_strconcat(home, s + 5, NULL);
	if (s[0] != '/')
		return g_build_filename(home, s, NULL);
	return g_steal_pointer(&s);
}

static char *sanitize_token(const char *raw, const char *fallback, size_t max_len)
{
	GString *out = g_string_new(NULL);
	bool dash = false;
	for (const char *p = raw ? raw : ""; *p; p++) {
		if (g_ascii_isalnum(*p) || *p == '_' || *p == '.' || *p == '-') {
			g_string_append_c(out, *p);
			dash = false;
		} else if (!dash) {
			g_string_append_c(out, '-');
			dash = true;
		}
	}
	size_t start = 0;
	while (start < out->len && strchr("._-", out->str[start]))
		start++;
	if (start)
		g_string_erase(out, 0, (gssize)start);
	while (out->len && strchr("._-", out->str[out->len - 1]))
		g_string_truncate(out, out->len - 1);
	if (!out->len)
		g_string_assign(out, fallback);
	if (out->len > max_len)
		g_string_truncate(out, max_len);
	return g_string_free(out, false);
}

static char *safe_device_id(const char *raw)
{
	if (raw && *raw)
		return sanitize_token(raw, "device", 80);
	const char *host = g_getenv("HOSTNAME");
	if (!host || !*host)
		host = g_get_host_name();
	return sanitize_token(host, "device", 80);
}

static char *safe_snapshot_filename(const char *raw_file, const char *raw_device)
{
	g_autofree char *dev = safe_device_id(raw_device);
	const char *base = raw_file && *raw_file ? strrchr(raw_file, '/') : NULL;
	const char *name = base ? base + 1 : (raw_file && *raw_file ? raw_file : dev);
	g_autofree char *clean = sanitize_token(name, dev, 95);
	if (g_str_has_suffix(clean, ".json"))
		return g_steal_pointer(&clean);
	return g_strconcat(clean, ".json", NULL);
}

static gint64 combine_num(bool additive, gint64 cur, gint64 val)
{
	return additive ? cur + val : MAX(cur, val);
}

static json_object *aggregate_snapshots(GPtrArray *snapshots, gint64 current_ms)
{
	char dates[7][16];
	g_autoptr(GDateTime) now = g_date_time_new_from_unix_local(current_ms / 1000);
	for (int i = 0; i < 7; i++) {
		g_autoptr(GDateTime) d = now ? g_date_time_add_days(now, i - 6) : NULL;
		g_autofree char *fmt = d ? g_date_time_format(d, "%Y-%m-%d") : g_strdup("");
		g_strlcpy(dates[i], fmt, sizeof(dates[i]));
	}

	struct acc {
		char *name;
		bool ready, has_local, has_prompt, tokens_avail;
		gint64 today_prompts, today_sessions, today_tokens;
		gint64 total_prompts, total_sessions, active_days;
		gint64 recent[7];
		GHashTable *active_dates;
		GHashTable *devices;
		json_object *model_usage;
	};
	GHashTable *by_provider = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTable *all_devices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	for (guint i = 0; i < snapshots->len; i++) {
		json_object *snap = g_ptr_array_index(snapshots, i);
		g_autofree char *dev = safe_device_id(dock_json_str(snap, "deviceId", "device"));
		g_hash_table_add(all_devices, g_strdup(dev));
		json_object *sp = dock_json_member(snap, "providers");
		if (!json_object_is_type(sp, json_type_object))
			continue;
		json_object_object_foreach(sp, pid, stats) {
			if (!json_object_is_type(stats, json_type_object))
				continue;
			struct acc *a = g_hash_table_lookup(by_provider, pid);
			if (!a) {
				a = g_new0(struct acc, 1);
				a->tokens_avail = true;
				a->active_dates = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
				a->devices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
				a->model_usage = json_object_new_object();
				g_hash_table_insert(by_provider, g_strdup(pid), a);
			}
			g_hash_table_add(a->devices, g_strdup(dev));
			const char *pname = dock_json_str(stats, "providerName", "");
			if (*pname && (!a->name || !*a->name)) {
				g_free(a->name);
				a->name = g_strdup(pname);
			}
			a->ready |= json_flag(stats, "ready", false);
			a->has_local |= json_flag(stats, "hasLocalStats", true);
			a->has_prompt |= json_flag(stats, "hasPromptStats", true);
			a->tokens_avail = a->tokens_avail && json_flag(stats, "tokensAvailable", true);
			bool additive = strcmp(dock_json_str(stats, "scope", "device"), "account") != 0;
			a->today_prompts = combine_num(additive, a->today_prompts, json_i64(stats, "todayPrompts"));
			a->today_sessions = combine_num(additive, a->today_sessions, json_i64(stats, "todaySessions"));
			a->today_tokens = combine_num(additive, a->today_tokens, json_i64(stats, "todayTotalTokens"));
			a->total_prompts = combine_num(additive, a->total_prompts, json_i64(stats, "totalPrompts"));
			a->total_sessions = combine_num(additive, a->total_sessions, json_i64(stats, "totalSessions"));
			a->active_days = MAX(a->active_days, json_i64(stats, "activeDays"));

			json_object *ad = dock_json_member(stats, "activeDates");
			if (json_object_is_type(ad, json_type_array)) {
				size_t n = json_object_array_length(ad);
				for (size_t j = 0; j < n; j++) {
					json_object *e = json_object_array_get_idx(ad, j);
					if (json_object_is_type(e, json_type_string))
						g_hash_table_add(a->active_dates, g_strdup(json_object_get_string(e)));
				}
			}

			json_object *rd = dock_json_member(stats, "recentDays");
			if (json_object_is_type(rd, json_type_array)) {
				size_t n = json_object_array_length(rd);
				for (size_t j = 0; j < n; j++) {
					json_object *d = json_object_array_get_idx(rd, j);
					const char *ds = dock_json_str(d, "date", "");
					for (int k = 0; k < 7; k++) {
						if (!strcmp(ds, dates[k]))
							a->recent[k] = combine_num(additive, a->recent[k],
								json_i64(d, "messageCount"));
					}
				}
			}

			json_object *mu = dock_json_member(stats, "modelUsage");
			if (json_object_is_type(mu, json_type_object)) {
				static const char *const fields[] = {
					"inputTokens", "outputTokens",
					"cacheReadInputTokens", "cacheCreationInputTokens"
				};
				json_object_object_foreach(mu, mid, bucket) {
					if (!json_object_is_type(bucket, json_type_object))
						continue;
					json_object *dst = dock_json_member(a->model_usage, mid);
					if (!dst) {
						dst = json_object_new_object();
						json_object_object_add(a->model_usage, mid, dst);
					}
					for (size_t f = 0; f < G_N_ELEMENTS(fields); f++) {
						gint64 merged = combine_num(additive,
							json_i64(dst, fields[f]), json_i64(bucket, fields[f]));
						json_object_object_add(dst, fields[f], json_object_new_int64(merged));
					}
				}
			}
		}
	}

	json_object *out = json_object_new_object();
	json_object *out_providers = json_object_new_object();
	json_object_object_add(out, "schemaVersion", json_object_new_int(1));
	json_object_object_add(out, "deviceCount",
		json_object_new_int((int)g_hash_table_size(all_devices)));
	json_object_object_add(out, "providers", out_providers);

	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, by_provider);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		const char *pid = k;
		struct acc *a = v;
		json_object *p = json_object_new_object();
		int devs = (int)g_hash_table_size(a->devices);
		json_object_object_add(p, "providerId", json_object_new_string(pid));
		json_object_object_add(p, "providerName", json_object_new_string(a->name ? a->name : pid));
		json_object_object_add(p, "ready", json_object_new_boolean(a->ready || devs > 0));
		json_object_object_add(p, "hasLocalStats", json_object_new_boolean(a->has_local));
		json_object_object_add(p, "hasPromptStats", json_object_new_boolean(a->has_prompt));
		json_object_object_add(p, "tokensAvailable", json_object_new_boolean(a->tokens_avail));
		json_object_object_add(p, "todayPrompts", json_object_new_int64(a->today_prompts));
		json_object_object_add(p, "todaySessions", json_object_new_int64(a->today_sessions));
		json_object_object_add(p, "todayTotalTokens", json_object_new_int64(a->today_tokens));
		json_object_object_add(p, "totalPrompts", json_object_new_int64(a->total_prompts));
		json_object_object_add(p, "totalSessions", json_object_new_int64(a->total_sessions));
		json_object_object_add(p, "activeDays",
			json_object_new_int64(MAX(a->active_days, (gint64)g_hash_table_size(a->active_dates))));
		json_object_object_add(p, "deviceCount", json_object_new_int(devs));
		json_object *rd = json_object_new_array();
		for (int d = 0; d < 7; d++) {
			json_object *entry = json_object_new_object();
			json_object_object_add(entry, "date", json_object_new_string(dates[d]));
			json_object_object_add(entry, "messageCount", json_object_new_int64(a->recent[d]));
			json_object_array_add(rd, entry);
		}
		json_object_object_add(p, "recentDays", rd);
		json_object_object_add(p, "modelUsage", a->model_usage);
		json_object_object_add(out_providers, pid, p);
		g_free(a->name);
		g_hash_table_unref(a->active_dates);
		g_hash_table_unref(a->devices);
		g_free(a);
	}
	g_hash_table_unref(by_provider);
	g_hash_table_unref(all_devices);
	return out;
}

static void run_sync(void)
{
	sync_dirty = false;
	g_clear_pointer(&sync_status, g_free);
	if (!sync_configured()) {
		g_clear_pointer(&aggregate_data, json_object_put);
		return;
	}
	g_autofree char *dir = expand_path(sync_dir_cfg);
	if (!*dir || !tam_fs_mkdir_p(dir, 0700)) {
		sync_status = g_strdup("Usage sync mkdir failed");
		return;
	}
	g_autofree char *file = safe_snapshot_filename(sync_file_cfg, sync_device_cfg);
	g_autofree char *dev = safe_device_id(sync_device_cfg);
	g_autofree char *snap_path = g_build_filename(dir, file, NULL);

	json_object *snap = json_object_new_object();
	json_object *pmap = json_object_new_object();
	json_object_object_add(snap, "schemaVersion", json_object_new_int(1));
	json_object_object_add(snap, "deviceId", json_object_new_string(dev));
	for (guint i = 0; local_records && i < local_records->len; i++) {
		struct local_record *r = g_ptr_array_index(local_records, i);
		if (!provider_enabled(r->id))
			continue;
		json_object *copy = NULL;
		if (json_object_deep_copy(r->doc, &copy, NULL) == 0 && copy) {
			json_object_object_del(copy, "limits");
			json_object_object_del(copy, "balance");
			json_object_object_add(copy, "providerId", json_object_new_string(r->id));
			json_object_object_add(copy, "providerName",
				json_object_new_string(dock_json_str(r->doc, "name", r->id)));
			json_object_object_add(pmap, r->id, copy);
		}
	}
	json_object_object_add(snap, "providers", pmap);
	const char *json = json_object_to_json_string_ext(snap, JSON_C_TO_STRING_PRETTY);
	g_autofree char *bytes = g_strconcat(json, "\n", NULL);
	if (!tam_fs_write_atomic(snap_path, bytes, strlen(bytes), 0600, 0))
		sync_status = g_strdup("Usage sync write failed");
	json_object_put(snap);

	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d) {
		if (!sync_status)
			sync_status = g_strdup("Usage sync scan failed");
		return;
	}
	GPtrArray *snaps = g_ptr_array_new_with_free_func(put_json);
	const char *entry;
	while ((entry = g_dir_read_name(d))) {
		if (!g_str_has_suffix(entry, ".json"))
			continue;
		g_autofree char *full = g_build_filename(dir, entry, NULL);
		json_object *doc = dock_json_read_file(full, JSON_LIMIT, json_type_object, NULL);
		if (doc && dock_json_member(doc, "providers"))
			g_ptr_array_add(snaps, doc);
		else
			json_object_put(doc);
	}
	g_dir_close(d);
	g_clear_pointer(&aggregate_data, json_object_put);
	aggregate_data = aggregate_snapshots(snaps, now_ms());
	g_ptr_array_unref(snaps);
}

/* ---------------- State rebuild & updater ---------------- */

static void render_panel(void);
static void run_update(enum update_kind kind, const char *const *only_ids);

static bool retry_timer_fired(void *unused)
{
	(void)unused;
	retry_timer = 0;
	if (!enabled || !local_records)
		return false;
	GPtrArray *ids = g_ptr_array_new();
	for (guint i = 0; i < local_records->len; i++) {
		struct local_record *r = g_ptr_array_index(local_records, i);
		if (json_flag(r->doc, "retryAdvised", false) && provider_enabled(r->id))
			g_ptr_array_add(ids, r->id);
	}
	if (ids->len) {
		g_ptr_array_add(ids, NULL);
		run_update(UPDATE_LIMITS, (const char *const *)ids->pdata);
	}
	g_ptr_array_free(ids, true);
	return false;
}

static void schedule_limits_retry(void)
{
	bool advising = false;
	for (guint i = 0; local_records && i < local_records->len; i++) {
		struct local_record *r = g_ptr_array_index(local_records, i);
		if (json_flag(r->doc, "retryAdvised", false) && provider_enabled(r->id)) {
			advising = true;
			break;
		}
	}
	if (retry_timer) {
		atom_loop_timer_cancel(atom_main_loop(), retry_timer);
		retry_timer = 0;
	}
	if (advising && enabled && !offline)
		retry_timer = atom_loop_timer(atom_main_loop(), RETRY_DELAY_MS, retry_timer_fired, NULL);
}

static int compare_str_ptrs(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void rebuild_providers(void)
{
	if (sync_dirty)
		run_sync();
	gint64 current_ms = now_ms();
	g_ptr_array_set_size(providers, 0);
	GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
	json_object *synced_map = sync_configured() ? dock_json_member(aggregate_data, "providers") : NULL;
	int total_devices = (int)json_i64(aggregate_data, "deviceCount");

	for (guint i = 0; local_records && i < local_records->len; i++) {
		struct local_record *r = g_ptr_array_index(local_records, i);
		g_hash_table_add(seen, r->id);
		if (!provider_enabled(r->id))
			continue;
		json_object *synced = synced_map ? dock_json_member(synced_map, r->id) : NULL;
		int devs = synced ? (int)json_i64(synced, "deviceCount") : 0;
		struct provider *p = build_provider(r->doc, synced, devs ? devs : total_devices, current_ms);
		if (p && provider_has_data(p))
			g_ptr_array_add(providers, p);
		else if (p)
			free_provider(p);
	}

	if (json_object_is_type(synced_map, json_type_object)) {
		GPtrArray *extra = g_ptr_array_new();
		json_object_object_foreach(synced_map, sid, stats) {
			(void)stats;
			if (!g_hash_table_contains(seen, sid) && provider_enabled(sid))
				g_ptr_array_add(extra, sid);
		}
		g_ptr_array_sort(extra, compare_str_ptrs);
		for (guint i = 0; i < extra->len; i++) {
			const char *sid = g_ptr_array_index(extra, i);
			json_object *stats = dock_json_member(synced_map, sid);
			json_object *stub = json_object_new_object();
			json_object_object_add(stub, "id", json_object_new_string(sid));
			json_object_object_add(stub, "name",
				json_object_new_string(dock_json_str(stats, "providerName", sid)));
			int devs = (int)json_i64(stats, "deviceCount");
			struct provider *p = build_provider(stub, stats, devs ? devs : total_devices, current_ms);
			json_object_put(stub);
			if (p && provider_has_data(p))
				g_ptr_array_add(providers, p);
			else if (p)
				free_provider(p);
		}
		g_ptr_array_free(extra, true);
	}
	g_hash_table_unref(seen);

	g_free(tooltip);
	tooltip = format_bar_hover();
	render_panel();
	if (changed_cb)
		changed_cb();
}

static bool rescan_usage_dir(void)
{
	if (!usage_dir)
		return false;
	GDir *d = g_dir_open(usage_dir, 0, NULL);
	if (!d) {
		if (local_records->len) {
			g_ptr_array_set_size(local_records, 0);
			sync_dirty = true;
			return true;
		}
		return false;
	}
	GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
	const char *entry;
	while ((entry = g_dir_read_name(d))) {
		if (entry[0] == '.' || !g_str_has_suffix(entry, ".json"))
			continue;
		size_t n = strlen(entry) - 5;
		if (n > 0)
			g_ptr_array_add(ids, g_strndup(entry, n));
	}
	g_dir_close(d);
	g_ptr_array_sort(ids, compare_str_ptrs);

	bool changed = false;
	GHashTable *existing = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < local_records->len; i++) {
		struct local_record *r = g_ptr_array_index(local_records, i);
		g_hash_table_insert(existing, r->id, r);
	}

	GPtrArray *next = g_ptr_array_new_with_free_func(free_local_record);
	for (guint i = 0; i < ids->len; i++) {
		const char *id = g_ptr_array_index(ids, i);
		g_autofree char *path = g_strdup_printf("%s/%s.json", usage_dir, id);
		struct local_record *prev = g_hash_table_lookup(existing, id);
		struct stat stamp = prev ? prev->stamp : (struct stat){0};
		json_object *doc = dock_json_read_file(path, JSON_LIMIT, json_type_object, &stamp);
		if (doc) {
			struct local_record *rec = g_new0(struct local_record, 1);
			rec->id = g_strdup(id);
			rec->stamp = stamp;
			rec->doc = doc;
			g_ptr_array_add(next, rec);
			changed = true;
		} else if (prev) {
			struct stat st;
			if (stat(path, &st) == 0 && dock_same_file(&st, &prev->stamp)) {
				struct local_record *keep = g_new0(struct local_record, 1);
				keep->id = g_strdup(prev->id);
				keep->stamp = prev->stamp;
				keep->doc = json_object_get(prev->doc);
				g_ptr_array_add(next, keep);
			} else {
				changed = true;
			}
		}
	}
	if (next->len != local_records->len)
		changed = true;
	g_hash_table_unref(existing);
	g_ptr_array_unref(ids);
	g_ptr_array_unref(local_records);
	local_records = next;
	if (changed) {
		sync_dirty = true;
		schedule_limits_retry();
	}
	return changed;
}

static bool pump(void *unused)
{
	(void)unused;
	if (loop)
		tam_loop_iterate(loop, 0);
	if (!update_job) {
		pump_timer = 0;
		return false;
	}
	return true;
}

static void update_done(tam_exec_result_t *res, void *unused)
{
	(void)res;
	(void)unused;
	g_clear_pointer(&update_job, tam_exec_finish);
	if (rescan_usage_dir())
		rebuild_providers();
	if (pending_update != UPDATE_NONE) {
		enum update_kind next = pending_update;
		pending_update = UPDATE_NONE;
		run_update(next, NULL);
	}
}

static void run_update(enum update_kind kind, const char *const *only_ids)
{
	if (offline || !loop)
		return;
	if (update_job) {
		if (kind == UPDATE_FORCE || pending_update == UPDATE_NONE)
			pending_update = kind;
		return;
	}
	g_autofree char *helper = dock_plugin_helper(AGENTS_ID, "bin/tam-agent-usage-update");
	if (!helper)
		return;
	static const char *const env_keys[] = {
		"HOME", "TZ", "LANG", "LC_ALL",
		"XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR",
		"CLAUDE_CONFIG_DIR", "CODEX_HOME", NULL
	};
	g_auto(GStrv) env = dock_closed_env(env_keys);
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, helper);
	if (kind == UPDATE_FORCE)
		g_ptr_array_add(argv, "--force");
	else if (kind == UPDATE_LIMITS)
		g_ptr_array_add(argv, "--limits-only");
	if (disabled_providers) {
		GHashTableIter it;
		gpointer k, v;
		g_hash_table_iter_init(&it, disabled_providers);
		while (g_hash_table_iter_next(&it, &k, &v)) {
			g_ptr_array_add(argv, "--except");
			g_ptr_array_add(argv, k);
		}
	}
	for (size_t i = 0; only_ids && only_ids[i]; i++)
		g_ptr_array_add(argv, (gpointer)only_ids[i]);
	g_ptr_array_add(argv, NULL);

	tam_exec_opts_t opts = {
		.timeout_ms = UPDATE_TIMEOUT_MS,
		.max_output = OUTPUT_LIMIT,
	};
	update_job = tam_exec_start(loop, (const char *const *)argv->pdata, &opts, update_done, NULL);
	g_ptr_array_free(argv, true);
	if (update_job && !pump_timer)
		pump_timer = atom_loop_timer(atom_main_loop(), 20, pump, NULL);
}

/* ---------------- Panel UI ---------------- */

static void draw_meter(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	const struct meter_spec *m = data;
	int radius = MAX(1, area.h / 2);
	atom_color bg = atom_widget_color(canvas, "surface");
	atom_color fg = atom_widget_color(canvas, m->alarming ? "danger" : "fg");
	atom_color track = atom_color_mix(bg, fg, 36);
	atom_color fill = m->alarming ? fg : (m->bright ? fg : atom_color_mix(bg, fg, 145));
	atom_draw_rrect(s, area, radius, track);
	int w = (int)llround(CLAMP(m->ratio, 0.0, 1.0) * (double)area.w);
	if (w > 0) {
		struct atom_rect filled = { area.x, area.y, w, area.h };
		atom_draw_rrect(s, filled, radius, fill);
	}
}

static void free_meter(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static atom_widget *meter_add(atom_widget *parent, double ratio, bool alarming,
	bool bright, int height)
{
	struct meter_spec *spec = g_new0(struct meter_spec, 1);
	spec->ratio = ratio;
	spec->alarming = alarming;
	spec->bright = bright;
	atom_widget *canvas = atom_canvas_add(parent, draw_meter, spec);
	if (!canvas || atom_on(canvas, ATOM_DESTROY, free_meter, spec) != 0) {
		atom_del(canvas);
		g_free(spec);
		return NULL;
	}
	atom_min_size(canvas, 40, height);
	atom_expand(canvas, 1, 0);
	return canvas;
}

static void select_provider_index(int index)
{
	if (!providers || !providers->len)
		return;
	int n = (int)providers->len;
	int wrapped = ((index % n) + n) % n;
	struct provider *p = g_ptr_array_index(providers, (guint)wrapped);
	if (g_strcmp0(selected_id, p->id) == 0)
		return;
	g_free(selected_id);
	selected_id = g_strdup(p->id);
	render_panel();
	if (changed_cb)
		changed_cb();
}

static void switch_clicked(atom_widget *button, void *data)
{
	(void)button;
	select_provider_index(GPOINTER_TO_INT(data));
}

static void refresh_clicked(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	agents_refresh();
}

static void launch_clicked(atom_widget *button, void *unused)
{
	(void)unused;
	void (*close_cb)(void) = open_panel ? open_panel->close_cb : NULL;
	agents_launch(button);
	if (close_cb)
		close_cb();
}

static void key_prev(atom_widget *w, void *unused)
{
	(void)w;
	(void)unused;
	size_t idx = 0;
	selected_provider(&idx);
	select_provider_index((int)idx - 1);
}

static void key_next(atom_widget *w, void *unused)
{
	(void)w;
	(void)unused;
	agents_next();
}

static void key_refresh(atom_widget *w, void *unused)
{
	(void)w;
	(void)unused;
	agents_refresh();
}

static char *hero_meta(const struct provider *p)
{
	if (*p->usage_status)
		return g_strdup(p->usage_status);
	if (!*p->tier_label)
		return g_strdup("Subscription");
	g_autofree char *s = g_strdup(p->tier_label);
	s[0] = (char)g_ascii_toupper(s[0]);
	return g_steal_pointer(&s);
}

static void render_panel(void)
{
	if (!open_panel)
		return;
	atom_del(open_panel->content);
	open_panel->content = atom_box_add(open_panel->root, ATOM_VERTICAL);
	if (!open_panel->content)
		return;
	atom_expand(open_panel->content, 1, 1);
	atom_box_padding_set(open_panel->content, 0);
	atom_box_spacing_set(open_panel->content, 8);

	atom_widget *scroller = atom_scroller_add(open_panel->content);
	if (!scroller)
		return;
	atom_expand(scroller, 1, 1);
	atom_scroller_keyboard_set(scroller, true);
	atom_widget *col = atom_box_add(scroller, ATOM_VERTICAL);
	if (!col)
		return;
	atom_box_padding_set(col, 4);
	atom_box_spacing_set(col, 8);

	size_t active_idx = 0;
	const struct provider *p = selected_provider(&active_idx);
	if (!p) {
		atom_widget *empty = atom_label_add(col,
			"No AI coding subscriptions found.\nAgents show up here once you've used them.");
		atom_style(empty, "muted");
		atom_label_wrap_set(empty, true);
		return;
	}

	gint64 current_ms = now_ms();
	/* Hero + quick actions */
	atom_widget *header = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(header, 0);
	atom_box_spacing_set(header, 6);
	atom_widget *hero = atom_box_add(header, ATOM_VERTICAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 2);
	atom_expand(hero, 1, 0);
	atom_widget *title = atom_label_add(hero, p->name);
	atom_style(title, "title");
	g_autofree char *meta = hero_meta(p);
	atom_widget *sub = atom_label_add(hero, meta);
	atom_style(sub, *p->usage_status ? "danger" : "muted");
	atom_widget *refresh_btn = dock_button_add(header, "Refresh", refresh_clicked, NULL);
	if (refresh_btn)
		atom_style(refresh_btn, "flat");
	atom_widget *launch_btn = dock_button_add(header, "Launch", launch_clicked, NULL);
	if (launch_btn)
		atom_style(launch_btn, "flat");

	/* Provider switch row */
	if (providers->len > 1) {
		atom_widget *tabs = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(tabs, 0);
		atom_box_spacing_set(tabs, 4);
		for (guint i = 0; i < providers->len; i++) {
			struct provider *item = g_ptr_array_index(providers, i);
			atom_widget *tab = dock_button_add(tabs, item->name,
				switch_clicked, GINT_TO_POINTER((int)i));
			if (tab) {
				atom_expand(tab, 1, 0);
				atom_style(tab, i == active_idx ? "accent" : "flat");
			}
		}
	}

	/* Auth / status notice */
	if (*p->usage_status && *p->auth_help) {
		atom_widget *card = atom_box_add(col, ATOM_VERTICAL);
		atom_style(card, "card");
		atom_box_padding_set(card, 8);
		atom_widget *help = atom_label_add(card, p->auth_help);
		atom_style(help, "small");
		atom_label_wrap_set(help, true);
	}

	/* Balance section */
	if (p->balance.present) {
		atom_separator_add(col);
		atom_widget *hdr = atom_label_add(col, "BALANCE");
		atom_style(hdr, "heading");
		atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(row, 0);
		atom_widget *lbl = atom_label_add(row, "Prepaid credits");
		atom_expand(lbl, 1, 0);
		g_autofree char *rem = format_money(p->balance.remaining, p->balance.currency);
		atom_widget *val = atom_label_add(row, rem);
		bool bal_alarm = provider_balance_alarming(p);
		if (bal_alarm)
			atom_style(val, "danger");
		if (p->balance.funded > 0.0) {
			meter_add(col, p->balance.remaining / p->balance.funded, bal_alarm, true, 6);
			g_autofree char *spent = format_money(p->balance.spent, p->balance.currency);
			g_autofree char *funded = format_money(p->balance.funded, p->balance.currency);
			g_autofree char *detail = g_strdup_printf("%s spent of %s funded%s",
				spent, funded, p->balance.estimated ? " \xc2\xb7 estimated" : "");
			atom_widget *det = atom_label_add(col, detail);
			atom_style(det, "muted");
		}
	}

	/* Limits section */
	if (p->limits && p->limits->len) {
		atom_separator_add(col);
		atom_widget *hdr = atom_label_add(col, "LIMITS");
		atom_style(hdr, "heading");
		for (guint i = 0; i < p->limits->len; i++) {
			const struct limit_window *w = &g_array_index(p->limits, struct limit_window, i);
			bool alarm = w->percent >= 0.9;
			atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
			atom_box_padding_set(row, 0);
			atom_widget *lbl = atom_label_add(row, w->title);
			atom_expand(lbl, 1, 0);
			g_autofree char *pct = g_strdup_printf("%d%%", (int)llround(w->percent * 100.0));
			atom_widget *val = atom_label_add(row, pct);
			atom_style(val, alarm ? "danger" : "small");
			meter_add(col, w->percent, alarm, true, 6);
			g_autofree char *rst = reset_line(w->reset_at, w->reset_ms, current_ms);
			if (*rst) {
				atom_widget *rl = atom_label_add(col, rst);
				atom_style(rl, "muted");
			}
		}
	}

	/* Usage by day */
	if (p->recent_days && p->recent_days->len) {
		atom_separator_add(col);
		atom_widget *hdr = atom_label_add(col,
			p->tokens_available ? "TOKENS BY DAY" : "PROMPTS BY DAY");
		atom_style(hdr, "heading");
		gint64 peak = 1;
		for (guint i = 0; i < p->recent_days->len; i++) {
			const struct day_row *d = &g_array_index(p->recent_days, struct day_row, i);
			if (d->count > peak)
				peak = d->count;
		}
		g_autofree char *today = today_date_str(current_ms);
		for (guint i = 0; i < p->recent_days->len; i++) {
			const struct day_row *d = &g_array_index(p->recent_days, struct day_row, i);
			bool is_today = !strcmp(d->date, today);
			char dlabel[24];
			g_autofree char *tip = NULL;
			day_label_and_tooltip(p, d, is_today, dlabel, sizeof(dlabel), &tip);
			atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
			atom_box_padding_set(row, 0);
			atom_box_spacing_set(row, 8);
			atom_widget *dl = atom_label_add(row, dlabel);
			atom_min_size(dl, 48, 0);
			atom_style(dl, is_today ? "small" : "muted");
			atom_widget *bar = meter_add(row, (double)d->count / (double)peak,
				false, is_today, 6);
			g_autofree char *val_str = p->tokens_available ?
				format_token_count(d->count) :
				g_strdup_printf("%" G_GINT64_FORMAT, d->count);
			atom_widget *vl = atom_label_add(row, val_str);
			atom_min_size(vl, 48, 0);
			atom_style(vl, is_today ? "small" : "muted");
			if (tip) {
				atom_tooltip_set(dl, tip);
				if (bar)
					atom_tooltip_set(bar, tip);
				atom_tooltip_set(vl, tip);
			}
		}
	}

	/* Tokens by model */
	if (p->tokens_available && p->models && p->models->len) {
		atom_separator_add(col);
		atom_widget *hdr = atom_label_add(col, "TOKENS BY MODEL");
		atom_style(hdr, "heading");
		gint64 top = MAX(1, g_array_index(p->models, struct model_row, 0).total);
		for (guint i = 0; i < p->models->len; i++) {
			const struct model_row *m = &g_array_index(p->models, struct model_row, i);
			g_autofree char *in_s = format_token_count(m->input);
			g_autofree char *out_s = format_token_count(m->output);
			g_autofree char *cr_s = format_token_count(m->cache_read);
			g_autofree char *cw_s = format_token_count(m->cache_write);
			g_autofree char *tip = g_strdup_printf("In %s \xc2\xb7 out %s \xc2\xb7 cache read %s \xc2\xb7 cache write %s",
				in_s, out_s, cr_s, cw_s);
			atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
			atom_box_padding_set(row, 0);
			atom_box_spacing_set(row, 8);
			atom_widget *ml = atom_label_add(row, m->name);
			atom_expand(ml, 1, 0);
			g_autofree char *tot = format_token_count(m->total);
			atom_widget *mv = atom_label_add(row, tot);
			atom_style(mv, "muted");
			atom_widget *bar = meter_add(col, (double)m->total / (double)top, false, false, 4);
			atom_tooltip_set(ml, tip);
			atom_tooltip_set(mv, tip);
			if (bar)
				atom_tooltip_set(bar, tip);
		}
	}

	/* Sync & version footer */
	if (sync_status && *sync_status) {
		atom_widget *sf = atom_label_add(col, sync_status);
		atom_style(sf, "muted");
	} else if (p->sync_enabled && p->sync_device_count > 0) {
		g_autofree char *merged = g_strdup_printf("Merged from %d device%s",
			p->sync_device_count, p->sync_device_count == 1 ? "" : "s");
		atom_widget *sf = atom_label_add(col, merged);
		atom_style(sf, "muted");
	}
	atom_widget *vf = atom_label_add(col, "fred.agents v" AGENTS_VERSION);
	atom_style(vf, "muted");
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	rebuild_providers();
	return true;
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->tick_timer) {
		atom_loop_timer_cancel(atom_main_loop(), view->tick_timer);
		view->tick_timer = 0;
	}
	if (open_panel == view)
		open_panel = NULL;
	g_free(view);
}

bool agents_panel(atom_widget *parent, void (*close_cb)(void))
{
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	struct panel_view *view = g_new0(struct panel_view, 1);
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		atom_del(root);
		g_free(view);
		return false;
	}
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	atom_scope_key(root, 0, ATOM_KEY_H, key_prev, NULL);
	atom_scope_key(root, 0, ATOM_KEY_LEFT, key_prev, NULL);
	atom_scope_key(root, 0, ATOM_KEY_L, key_next, NULL);
	atom_scope_key(root, 0, ATOM_KEY_RIGHT, key_next, NULL);
	atom_scope_key(root, 0, ATOM_KEY_R, key_refresh, NULL);
	open_panel = view;
	view->tick_timer = atom_loop_timer(atom_main_loop(), PANEL_TICK_MS, panel_tick, NULL);
	rescan_usage_dir();
	rebuild_providers();
	run_update(UPDATE_LIMITS, NULL);
	return true;
}

/* ---------------- Public lifecycle & actions ---------------- */

static bool apply_settings(json_object *settings)
{
	bool changed = false;
	int interval = (int)dock_json_num(settings, "refreshIntervalSec", DEFAULT_REFRESH_SEC);
	interval = MAX(MIN_REFRESH_SEC, interval);
	if (interval != refresh_interval_sec) {
		refresh_interval_sec = interval;
		changed = true;
	}

	GHashTable *next_disabled = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	json_object *provs = dock_json_member(settings, "providers");
	if (json_object_is_type(provs, json_type_object)) {
		json_object_object_foreach(provs, id, cfg) {
			if (json_object_is_type(cfg, json_type_object) && !json_flag(cfg, "enabled", true))
				g_hash_table_add(next_disabled, g_strdup(id));
		}
	}
	bool disabled_diff = g_hash_table_size(next_disabled) != g_hash_table_size(disabled_providers);
	if (!disabled_diff) {
		GHashTableIter it;
		gpointer k, v;
		g_hash_table_iter_init(&it, next_disabled);
		while (g_hash_table_iter_next(&it, &k, &v))
			if (!g_hash_table_contains(disabled_providers, k))
				disabled_diff = true;
	}
	if (disabled_diff) {
		g_hash_table_unref(disabled_providers);
		disabled_providers = next_disabled;
		changed = true;
		sync_dirty = true;
	} else {
		g_hash_table_unref(next_disabled);
	}

	json_object *sm = dock_json_member(settings, "syncMode");
	if (!sm)
		sm = dock_json_member(settings, "syncEnabled");
	bool next_sync = parse_sync_enabled(sm);
	const char *next_dir = dock_json_str(settings, "syncDir", "");
	const char *next_file = dock_json_str(settings, "syncFileName", "");
	const char *next_dev = dock_json_str(settings, "syncDeviceId", "");
	if (next_sync != sync_enabled_cfg || g_strcmp0(next_dir, sync_dir_cfg) != 0 ||
	    g_strcmp0(next_file, sync_file_cfg) != 0 || g_strcmp0(next_dev, sync_device_cfg) != 0) {
		sync_enabled_cfg = next_sync;
		g_free(sync_dir_cfg);
		sync_dir_cfg = g_strdup(next_dir);
		g_free(sync_file_cfg);
		sync_file_cfg = g_strdup(next_file);
		g_free(sync_device_cfg);
		sync_device_cfg = g_strdup(next_dev);
		sync_dirty = true;
		changed = true;
	}
	return changed;
}

bool agents_visible(void)
{
	return providers && providers->len > 0;
}

bool agents_alarming(void)
{
	return provider_alarming(selected_provider(NULL));
}

const char *agents_tooltip(void)
{
	return tooltip ? tooltip : "AI Agent Usage\n\nfred.agents v" AGENTS_VERSION;
}

void agents_refresh(void)
{
	run_update(UPDATE_FORCE, NULL);
}

void agents_next(void)
{
	size_t idx = 0;
	selected_provider(&idx);
	select_provider_index((int)idx + 1);
}

void agents_launch(atom_widget *anchor)
{
	g_autofree char *helper = dock_tam_helper("tam-agent");
	const char *argv[] = { helper ? helper : "tam-agent", "--pick", NULL };
	if (tam_spawn_detached(argv) != 0 && anchor)
		atom_tooltip_show(anchor, "Could not launch tam-agent");
}

void agents_update(json_object *settings, bool active)
{
	bool newly_enabled = active && !enabled;
	enabled = active;
	if (!enabled) {
		if (retry_timer) {
			atom_loop_timer_cancel(atom_main_loop(), retry_timer);
			retry_timer = 0;
		}
		g_clear_pointer(&update_job, tam_exec_finish);
		pending_update = UPDATE_NONE;
		return;
	}
	bool cfg_changed = apply_settings(settings);
	bool files_changed = rescan_usage_dir();
	if (newly_enabled || cfg_changed || files_changed || sync_dirty)
		rebuild_providers();

	gint64 now_us = g_get_monotonic_time();
	if (newly_enabled || now_us >= next_refresh_us) {
		next_refresh_us = now_us + (gint64)refresh_interval_sec * G_USEC_PER_SEC;
		run_update(UPDATE_NORMAL, NULL);
	}
}

void agents_start(void (*changed)(void))
{
	changed_cb = changed;
	loop = tam_loop_new();
	offline = !g_strcmp0(g_getenv("TAMLINUX_AGENTS_OFFLINE"), "1");
	usage_dir = tam_xdg_path(TAM_XDG_STATE, "agents", "usage", false);
	local_records = g_ptr_array_new_with_free_func(free_local_record);
	providers = g_ptr_array_new_with_free_func(free_provider);
	disabled_providers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tooltip = format_bar_hover();
}

void agents_stop(void)
{
	if (pump_timer) {
		atom_loop_timer_cancel(atom_main_loop(), pump_timer);
		pump_timer = 0;
	}
	if (retry_timer) {
		atom_loop_timer_cancel(atom_main_loop(), retry_timer);
		retry_timer = 0;
	}
	if (open_panel && open_panel->tick_timer) {
		atom_loop_timer_cancel(atom_main_loop(), open_panel->tick_timer);
		open_panel->tick_timer = 0;
	}
	g_clear_pointer(&update_job, tam_exec_finish);
	g_clear_pointer(&loop, tam_loop_free);
	g_clear_pointer(&local_records, g_ptr_array_unref);
	g_clear_pointer(&providers, g_ptr_array_unref);
	g_clear_pointer(&disabled_providers, g_hash_table_unref);
	g_clear_pointer(&aggregate_data, json_object_put);
	g_clear_pointer(&usage_dir, free);
	g_clear_pointer(&selected_id, g_free);
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&sync_dir_cfg, g_free);
	g_clear_pointer(&sync_file_cfg, g_free);
	g_clear_pointer(&sync_device_cfg, g_free);
	g_clear_pointer(&sync_status, g_free);
	enabled = false;
	sync_enabled_cfg = false;
	sync_dirty = false;
	pending_update = UPDATE_NONE;
	next_refresh_us = 0;
	changed_cb = NULL;
}

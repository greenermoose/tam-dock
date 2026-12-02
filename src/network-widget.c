/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "network-widget.h"
#include "dock-util.h"
#include "dock-data.h"
#include <sys/param.h>
#include "network-bus.h"
#include <dbus/dbus.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>
#include <unistd.h>

#define NETWORK_VERSION "0.3.3"
#define STATUS_POLL_MS 8000
#define DETAILS_POLL_MS 1500
#define BAND_POLL_MS 4000
#define PHRASE_MS 2800
#define PING_HISTORY 24
#define PING_AVERAGE 5
#define OUTPUT_LIMIT 65536
#define WIFI_LIST_LIMIT 128
#define QR_CELL 3
#define QR_MAX 128

enum job_kind {
	JOB_NONE = 0,
	JOB_STATUS,
	JOB_DETAILS,
	JOB_BAND,
	JOB_DNS,
	JOB_QR,
	JOB_SPEED
};

struct status_info {
	char kind[16];
	char label[256];
	int strength;
	char frequency[32];
};

struct details_info {
	bool present;
	char iface[64];
	char type[16];
	char ip[64];
	char gateway[64];
	char ssid[256];
	char speed[32];
	char duplex[16];
	double rx_bytes;
	double tx_bytes;
	bool has_rx;
	bool has_router_key;
	bool has_internet_key;
	char router_ping_raw[32];
	char internet_ping_raw[32];
};

struct band_info {
	char band[16];
	char selected[16];
	char available[8][8];
	size_t available_count;
};

struct wifi_net {
	struct dock_wifi_ap ap;
	char ssid[256];
	int strength;
	char security[64];
	bool connected;
	bool known;
};

struct qr_matrix {
	char **rows;
	size_t rows_n;
	size_t cols;
	char meta_iface[64];
	char meta_security[64];
	char meta_ssid[256];
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	atom_widget *phrase_label;
	atom_widget *pass_entry;
	atom_widget *ident_entry;
	void (*close_cb)(void);
	int details_timer;
	int band_timer;
	int phrase_timer;
	size_t phrase_index;
	char password_key[256];
	char action_key[256];
	char action_kind[16];
	char failure_key[256];
	char failure_reason[64];
	char pending_band[16];
	char pending_dns[32];
	bool show_qr;
	bool speed_running;
	double speed_down;
	double speed_up;
	bool speed_has_down;
	bool speed_has_up;
};

static const char *const wifi_glyphs[] = {
	"\xf3\xb0\xa4\xaf", /* 󰤯 */
	"\xf3\xb0\xa4\x9f", /* 󰤟 */
	"\xf3\xb0\xa4\xa2", /* 󰤢 */
	"\xf3\xb0\xa4\xa5", /* 󰤥 */
	"\xf3\xb0\xa4\xa8", /* 󰤨 */
};

static const char *const phrases[] = {
	"Wiring bits", "Handling packets", "Sorting frames", "Hauling bytes",
	"Routing crumbs", "Counting collisions", "Bending light"
};

static void (*changed_cb)(void);
static bool enabled;
static bool offline;
static char *tooltip;
static char glyph_buf[16];
static struct status_info status;
static struct details_info details;
static struct band_info band;
static char dns_provider[32];
static bool wifi_station;
static bool wifi_enabled;
static bool nm_available;
static char route_iface[64];
static char nm_iface[64];
static dock_list *wifi_nets;
static char prev_iface[64];
static double prev_rx;
static double prev_tx;
static int64_t prev_sample_ms;
static double download_rate;
static double upload_rate;
static char ping_iface[64];
static double router_samples[PING_HISTORY];
static double internet_samples[PING_HISTORY];
static size_t router_count;
static size_t internet_count;
static double router_latency = -1;
static double internet_latency = -1;
static int packet_loss;
static bool has_internet_ping;
static bool has_transfer_stats;
static struct panel_view *open_panel;
static tam_exec_proc_t *jobs[JOB_SPEED + 1];
static int status_timer;
static struct qr_matrix qr;
static char *spawn_count_env;

/* ---------- time ---------- */

static int64_t now_ms(void)
{
	return dock_wall_us() / 1000;
}

/* ---------- pure helpers (unit-tested) ---------- */

static char *decode_iw_ssid(const char *raw)
{
	if (!raw)
		return dock_duplicate("");
	dock_text *out = dock_text_new(NULL);
	for (const char *p = raw; *p; ) {
		if (p[0] == '\\' && p[1] == 'x' && ascii_hex(p[2]) &&
		    ascii_hex(p[3])) {
			char hex[3] = { p[2], p[3], 0 };
			int byte = (int)strtol(hex, NULL, 16);
			if (byte < 32 || byte == 127)
				dock_text_char(out, '?');
			else
				dock_text_char(out, (char)byte);
			p += 4;
		} else {
			dock_text_char(out, *p++);
		}
	}
	return dock_text_take(out);
}

static void parse_network_status(const char *raw, struct status_info *out)
{
	memset(out, 0, sizeof(*out));
	dock_copy(out->kind, "disconnected", sizeof(out->kind));
	out->strength = -1;
	DOCK_OWNED(char) *line = dock_duplicate(raw ? raw : "disconnected\t\t\t");
	dock_chomp(line);
	/* dock_split drops empty trailing tokens and NUL-terminates the
	 * vector, so only walk slots that exist. */
	DOCK_OWNED(string_list) parts = dock_split(line, "\t", 4);
	const char *kind = parts[0];
	const char *label = kind ? parts[1] : NULL;
	const char *strength = label ? parts[2] : NULL;
	const char *freq = strength ? parts[3] : NULL;
	if (kind && *kind)
		dock_copy(out->kind, kind, sizeof(out->kind));
	if (label)
		dock_copy(out->label, label, sizeof(out->label));
	if (strength && *strength)
		out->strength = (int)strtol(strength, NULL, 10);
	else
		out->strength = -1;
	if (freq && *freq)
		dock_copy(out->frequency, freq, sizeof(out->frequency));
}

static int wifi_icon_index(int strength)
{
	int index = (int)ceil(strength / 20.0) - 1;
	if (index < 0)
		index = 0;
	if (index > 4)
		index = 4;
	return index;
}

static const char *wifi_icon_for(int strength)
{
	return wifi_glyphs[wifi_icon_index(strength)];
}

static const char *connection_icon(const char *kind, int signal)
{
	if (kind && !strcmp(kind, "wifi"))
		return wifi_icon_for(signal < 0 ? 0 : signal);
	if (kind && !strcmp(kind, "ethernet"))
		return NETWORK_GLYPH_ETHERNET;
	return NETWORK_GLYPH_DISCONNECTED;
}

static char *format_header_speed(const char *mbps)
{
	int v = mbps && *mbps ? (int)strtol(mbps, NULL, 10) : 0;
	if (v <= 0)
		return dock_duplicate("");
	if (v >= 1000) {
		if (v % 1000 == 0)
			return dock_format("%dgbit", v / 1000);
		return dock_format("%.1fgbit", v / 1000.0);
	}
	return dock_format("%dmbit", v);
}

static char *format_header_freq(const char *mhz)
{
	double v = mhz && *mhz ? strtod(mhz, NULL) : 0;
	if (!v)
		return dock_duplicate("");
	if (v >= 2400 && v < 2500)
		return dock_duplicate("2.4ghz");
	if (v >= 4900 && v < 5925)
		return dock_duplicate("5ghz");
	if (v >= 5925 && v < 7125)
		return dock_duplicate("6ghz");
	if (v >= 57000 && v < 71000)
		return dock_duplicate("60ghz");
	double ghz = v / 1000.0;
	if (fmod(ghz, 1.0) == 0)
		return dock_format("%.0fghz", ghz);
	return dock_format("%.1fghz", ghz);
}

static char *band_label(const char *band_id)
{
	if (!band_id || !*band_id)
		return dock_duplicate("");
	if (!strcmp(band_id, "auto"))
		return dock_duplicate("Auto");
	return dock_format("%sghz", band_id);
}

static char *band_section_title(const char *selected, const char *current)
{
	if (selected && strcmp(selected, "auto") != 0)
		return dock_duplicate("WI-FI BAND");
	DOCK_OWNED(char) *label = band_label(current);
	if (!label || !*label)
		return dock_duplicate("WI-FI BAND");
	DOCK_OWNED(char) *upper = dock_case_copy(label, -1, true);
	return dock_format("WI-FI BAND: %s", upper);
}

static char *band_tooltip(const char *band_id)
{
	if (!band_id || !*band_id)
		return dock_duplicate("");
	if (!strcmp(band_id, "auto"))
		return dock_duplicate("Let Wi-Fi pick the band");
	DOCK_OWNED(char) *label = band_label(band_id);
	return dock_format("Stay on %s", label);
}

static void parse_key_value(const char *raw, dock_table *out)
{
	DOCK_OWNED(string_list) lines = dock_split(raw ? raw : "", "\n", -1);
	for (size_t i = 0; lines[i]; i++) {
		const char *line = lines[i];
		if (!*line)
			continue;
		const char *tab = strchr(line, '\t');
		if (!tab)
			continue;
		DOCK_OWNED(char) *key = strndup(line, (size_t)(tab - line));
		const char *val = tab + 1;
		if (!strcmp(key, "ssid")) {
			DOCK_OWNED(char) *decoded = decode_iw_ssid(val);
			dock_table_put(out, key, dock_take_string(&decoded));
		} else {
			DOCK_OWNED(char) *trimmed = dock_duplicate(val);
			dock_strip(trimmed);
			dock_table_put(out, key, dock_take_string(&trimmed));
		}
	}
}

static void parse_band_status(const char *raw, struct band_info *out)
{
	memset(out, 0, sizeof(*out));
	dock_copy(out->selected, "auto", sizeof(out->selected));
	DOCK_OWNED(dock_table) *kv = dock_table_new(true);
	parse_key_value(raw, kv);
	const char *b = dock_table_get(kv, "band");
	const char *sel = dock_table_get(kv, "selected");
	const char *avail = dock_table_get(kv, "available");
	if (b)
		dock_copy(out->band, b, sizeof(out->band));
	if (sel && *sel)
		dock_copy(out->selected, sel, sizeof(out->selected));
	if (avail && *avail) {
		DOCK_OWNED(string_list) toks = dock_split(avail, " ", -1);
		for (size_t i = 0; toks[i] && out->available_count < TAM_ARRAY_LEN(out->available); i++) {
			if (!*toks[i])
				continue;
			dock_copy(out->available[out->available_count], toks[i],
				sizeof(out->available[0]));
			out->available_count++;
		}
	}
}

static void parse_details(const char *raw, struct details_info *out)
{
	memset(out, 0, sizeof(*out));
	if (!raw || !*raw)
		return;
	DOCK_OWNED(dock_table) *kv = dock_table_new(true);
	parse_key_value(raw, kv);
	const char *iface = dock_table_get(kv, "iface");
	if (!iface || !*iface)
		return;
	out->present = true;
	dock_copy(out->iface, iface, sizeof(out->iface));
	const char *type = dock_table_get(kv, "type");
	if (type)
		dock_copy(out->type, type, sizeof(out->type));
	const char *ip = dock_table_get(kv, "ip");
	if (ip)
		dock_copy(out->ip, ip, sizeof(out->ip));
	const char *gw = dock_table_get(kv, "gateway");
	if (gw)
		dock_copy(out->gateway, gw, sizeof(out->gateway));
	const char *ssid = dock_table_get(kv, "ssid");
	if (ssid)
		dock_copy(out->ssid, ssid, sizeof(out->ssid));
	const char *speed = dock_table_get(kv, "speed");
	if (speed)
		dock_copy(out->speed, speed, sizeof(out->speed));
	const char *duplex = dock_table_get(kv, "duplex");
	if (duplex)
		dock_copy(out->duplex, duplex, sizeof(out->duplex));
	if (dock_table_has(kv, "rx_bytes")) {
		out->has_rx = true;
		out->rx_bytes = strtod(dock_table_get(kv, "rx_bytes"), NULL);
		const char *tx = dock_table_get(kv, "tx_bytes");
		out->tx_bytes = strtod(tx ? tx : "0", NULL);
	}
	if (dock_table_has(kv, "router_ping_ms")) {
		out->has_router_key = true;
		const char *v = dock_table_get(kv, "router_ping_ms");
		dock_copy(out->router_ping_raw, v ? v : "", sizeof(out->router_ping_raw));
	}
	if (dock_table_has(kv, "internet_ping_ms")) {
		out->has_internet_key = true;
		const char *v = dock_table_get(kv, "internet_ping_ms");
		dock_copy(out->internet_ping_raw, v ? v : "", sizeof(out->internet_ping_raw));
	}
}

static char *format_bytes(double bytes)
{
	double n = (!isfinite(bytes) || bytes < 0) ? 0 : bytes;
	if (n < 1024)
		return dock_format("%d B", (int)llround(n));
	if (n < 1024 * 1024)
		return dock_format("%.1f KB", n / 1024.0);
	if (n < 1024.0 * 1024 * 1024)
		return dock_format("%.1f MB", n / (1024.0 * 1024));
	return dock_format("%.2f GB", n / (1024.0 * 1024 * 1024));
}

static char *format_rate(double bytes_per_sec)
{
	DOCK_OWNED(char) *b = format_bytes(bytes_per_sec);
	return dock_format("%s/s", b);
}

static char *format_packet_loss(int percent, bool has_samples)
{
	if (!has_samples)
		return dock_duplicate("--");
	if (percent <= 0)
		return dock_duplicate("0%");
	return dock_format("%d%%", percent);
}

static char *format_ping_latency(double ms, bool has_samples)
{
	if (!has_samples)
		return dock_duplicate("--");
	if (!isfinite(ms) || ms < 0)
		return dock_duplicate("Timeout");
	if (ms > 0 && ms < 10)
		return dock_format("%.1f ms", ms);
	return dock_format("%.0f ms", ms);
}

static bool requires_credentials(const char *security)
{
	if (!security || !*security)
		return true;
	if (!dock_ascii_compare(security, "open") || !dock_ascii_compare(security, "--") ||
	    !dock_ascii_compare(security, "owe") || dock_has_prefix(security, "OWE"))
		return false;
	return true;
}

static bool can_forget_network(const struct wifi_net *net)
{
	return net && net->known && !net->connected;
}

static int cmp_wifi(const void * a, const void * b)
{
	const struct wifi_net *x = *(struct wifi_net *const *)a;
	const struct wifi_net *y = *(struct wifi_net *const *)b;
	if (x->connected != y->connected)
		return x->connected ? -1 : 1;
	if (x->known != y->known)
		return x->known ? -1 : 1;
	return y->strength - x->strength;
}

static const char *wifi_section_title(dock_list *nets, size_t index)
{
	if (!nets || index >= nets->len)
		return "";
	struct wifi_net *net = (nets)->data[index];
	if (net->known && index == 0)
		return "KNOWN NETWORKS";
	if (!net->known && (index == 0 ||
	    ((struct wifi_net *)(nets)->data[index - 1])->known))
		return "OTHER NETWORKS";
	return "";
}

static void apply_throughput(const struct details_info *sample)
{
	int64_t now = now_ms();
	const char *iface = sample && sample->present ? sample->iface : "";
	double rx = sample && sample->has_rx ? sample->rx_bytes : 0;
	double tx = sample && sample->has_rx ? sample->tx_bytes : 0;
	if (!sample || !sample->has_rx) {
		has_transfer_stats = false;
		download_rate = upload_rate = 0;
		return;
	}
	has_transfer_stats = true;
	if (strcmp(iface, prev_iface) != 0 || prev_sample_ms == 0) {
		dock_copy(prev_iface, iface, sizeof(prev_iface));
		prev_rx = rx;
		prev_tx = tx;
		prev_sample_ms = now;
		download_rate = upload_rate = 0;
		return;
	}
	int64_t dt = now - prev_sample_ms;
	if (dt > 0) {
		download_rate = fmax(0.0, (rx - prev_rx) * 1000.0 / (double)dt);
		upload_rate = fmax(0.0, (tx - prev_tx) * 1000.0 / (double)dt);
	}
	dock_copy(prev_iface, iface, sizeof(prev_iface));
	prev_rx = rx;
	prev_tx = tx;
	prev_sample_ms = now;
}

static double ping_sample_value(const char *raw, bool *ok)
{
	*ok = false;
	if (!raw || !*raw)
		return NAN;
	char *end = NULL;
	errno = 0;
	double v = strtod(raw, &end);
	if (errno || end == raw || !isfinite(v) || v < 0)
		return NAN;
	*ok = true;
	return v;
}

static void append_ping(double *buf, size_t *count, double value)
{
	if (*count < PING_HISTORY) {
		buf[(*count)++] = value;
		return;
	}
	memmove(buf, buf + 1, (PING_HISTORY - 1) * sizeof(double));
	buf[PING_HISTORY - 1] = value;
}

static double average_ping(const double *buf, size_t count, size_t limit)
{
	if (!count)
		return -1;
	size_t start = count > limit ? count - limit : 0;
	double total = 0;
	size_t n = 0;
	for (size_t i = start; i < count; i++) {
		if (!isfinite(buf[i]) || buf[i] < 0)
			continue;
		total += buf[i];
		n++;
	}
	return n ? total / (double)n : -1;
}

static int ping_loss_percent(const double *buf, size_t count)
{
	if (!count)
		return 0;
	size_t lost = 0;
	for (size_t i = 0; i < count; i++)
		if (!isfinite(buf[i]))
			lost++;
	return (int)llround((lost * 100.0) / (double)count);
}

static void apply_ping(const struct details_info *sample)
{
	const char *iface = sample && sample->present ? sample->iface : "";
	if (!*iface || strcmp(iface, ping_iface) != 0) {
		dock_copy(ping_iface, iface, sizeof(ping_iface));
		router_count = internet_count = 0;
		router_latency = internet_latency = -1;
		packet_loss = 0;
		has_internet_ping = false;
	}
	if (!sample || !sample->present)
		return;
	if (sample->has_router_key) {
		bool ok = false;
		double v = ping_sample_value(sample->router_ping_raw, &ok);
		append_ping(router_samples, &router_count, ok ? v : NAN);
		router_latency = average_ping(router_samples, router_count, PING_AVERAGE);
	} else {
		router_count = 0;
		router_latency = -1;
	}
	if (sample->has_internet_key) {
		bool ok = false;
		double v = ping_sample_value(sample->internet_ping_raw, &ok);
		append_ping(internet_samples, &internet_count, ok ? v : NAN);
		internet_latency = average_ping(internet_samples, internet_count, PING_AVERAGE);
		packet_loss = ping_loss_percent(internet_samples, internet_count);
		has_internet_ping = internet_count > 0;
	} else {
		internet_count = 0;
		internet_latency = -1;
		packet_loss = 0;
		has_internet_ping = false;
	}
}

static char *build_tooltip(void)
{
	if (!strcmp(status.kind, "disconnected") || !*status.kind) {
		return dock_format("Disconnected\n\ntamlinux.network v%s", NETWORK_VERSION);
	}
	dock_text *out = dock_text_new(NULL);
	if (!strcmp(status.kind, "ethernet")) {
		DOCK_OWNED(char) *spd = format_header_speed(details.speed);
		dock_text_printf(out, "Ethernet %s",
			details.iface[0] ? details.iface : status.label);
		if (spd && *spd)
			dock_text_printf(out, " · %s", spd);
	} else {
		const char *name = details.ssid[0] ? details.ssid :
			(status.label[0] ? status.label : "Wi-Fi");
		dock_text_append(out, name);
		if (status.strength >= 0)
			dock_text_printf(out, " · %d%%", status.strength);
		DOCK_OWNED(char) *freq = format_header_freq(status.frequency);
		if (freq && *freq)
			dock_text_printf(out, " · %s", freq);
	}
	dock_text_char(out, '\n');
	if (details.ip[0])
		dock_text_printf(out, "IP %s", details.ip);
	if (details.gateway[0])
		dock_text_printf(out, "%sgw %s", details.ip[0] ? " · " : "", details.gateway);
	if (details.ip[0] || details.gateway[0])
		dock_text_char(out, '\n');
	if (has_transfer_stats) {
		DOCK_OWNED(char) *down = format_rate(download_rate);
		DOCK_OWNED(char) *up = format_rate(upload_rate);
		dock_text_printf(out, "Down %s · Up %s\n", down, up);
	}
	if (has_internet_ping) {
		DOCK_OWNED(char) *ping = format_ping_latency(internet_latency, true);
		dock_text_printf(out, "Ping %s\n", ping);
	}
	dock_text_printf(out, "\ntamlinux.network v%s", NETWORK_VERSION);
	return dock_text_take(out);
}

static void publish(void)
{
	dock_copy(glyph_buf, connection_icon(status.kind, status.strength), sizeof(glyph_buf));
	free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

/* ---------- closed-env spawn ---------- */

static char **closed_env_argv(void)
{
	static const char *const keys[] = {
		"HOME", "LC_ALL", "LANG", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME",
		"XDG_STATE_HOME", "XDG_CACHE_HOME", "DBUS_SYSTEM_BUS_ADDRESS", NULL
	};
	return dock_closed_env(keys);
}

static void bump_spawn(void)
{
	if (!spawn_count_env)
		return;
	const char *cur = getenv(spawn_count_env);
	int n = cur ? atoi(cur) : 0;
	DOCK_OWNED(char) *next = dock_format("%d", n + 1);
	setenv(spawn_count_env, next, true);
}

static void clear_job(enum job_kind kind)
{
	DOCK_CLEAR(&jobs[kind], tam_exec_finish);
}

static void free_wifi_net(void * p)
{
	free(p);
}

static void clear_wifi(void)
{
	if (wifi_nets)
		dock_list_trim(wifi_nets, 0);
}

static void free_qr(void)
{
	if (qr.rows) {
		for (size_t i = 0; i < qr.rows_n; i++)
			free(qr.rows[i]);
		free(qr.rows);
	}
	memset(&qr, 0, sizeof(qr));
}

/* ---------- offline fixture ---------- */

static bool load_fixture(void)
{
	const char *path = getenv("TAMLINUX_NETWORK_FIXTURE");
	if (!path || !*path)
		return false;
	dock_json *doc = dock_json_read_file(path, OUTPUT_LIMIT, DOCK_JSON_OBJECT, NULL);
	if (!doc)
		return false;
	memset(&status, 0, sizeof(status));
	memset(&details, 0, sizeof(details));
	memset(&band, 0, sizeof(band));
	dock_copy(status.kind, dock_json_str(doc, "kind", "disconnected"), sizeof(status.kind));
	dock_copy(status.label, dock_json_str(doc, "label", ""), sizeof(status.label));
	status.strength = (int)dock_json_num(doc, "signal", -1);
	dock_copy(status.frequency, dock_json_str(doc, "frequency", ""), sizeof(status.frequency));
	const char *iface = dock_json_str(doc, "iface", "");
	if (*iface) {
		details.present = true;
		dock_copy(details.iface, iface, sizeof(details.iface));
		dock_copy(details.type, dock_json_str(doc, "type", status.kind), sizeof(details.type));
		dock_copy(details.ip, dock_json_str(doc, "ip", ""), sizeof(details.ip));
		dock_copy(details.gateway, dock_json_str(doc, "gateway", ""), sizeof(details.gateway));
		dock_copy(details.ssid, dock_json_str(doc, "ssid", ""), sizeof(details.ssid));
		dock_copy(details.speed, dock_json_str(doc, "speed", ""), sizeof(details.speed));
		details.has_rx = dock_json_member(doc, "rx_bytes") != NULL;
		details.rx_bytes = dock_json_num(doc, "rx_bytes", 0);
		details.tx_bytes = dock_json_num(doc, "tx_bytes", 0);
		dock_json *rp = dock_json_member(doc, "router_ping_ms");
		if (rp) {
			details.has_router_key = true;
			if (dock_json_is_type(rp, DOCK_JSON_STRING))
				dock_copy(details.router_ping_raw, dock_json_get_string(rp),
					sizeof(details.router_ping_raw));
			else if (dock_json_is_type(rp, DOCK_JSON_DOUBLE) ||
				 dock_json_is_type(rp, DOCK_JSON_INT))
				snprintf(details.router_ping_raw, sizeof(details.router_ping_raw),
					"%g", dock_json_get_double(rp));
		}
		dock_json *ip = dock_json_member(doc, "internet_ping_ms");
		if (ip) {
			details.has_internet_key = true;
			if (dock_json_is_type(ip, DOCK_JSON_NULL))
				details.internet_ping_raw[0] = '\0';
			else if (dock_json_is_type(ip, DOCK_JSON_STRING))
				dock_copy(details.internet_ping_raw, dock_json_get_string(ip),
					sizeof(details.internet_ping_raw));
			else
				snprintf(details.internet_ping_raw, sizeof(details.internet_ping_raw),
					"%g", dock_json_get_double(ip));
		}
	}
	dock_json *b = dock_json_member(doc, "band");
	if (dock_json_is_type(b, DOCK_JSON_OBJECT)) {
		dock_copy(band.band, dock_json_str(b, "current", ""), sizeof(band.band));
		dock_copy(band.selected, dock_json_str(b, "selected", "auto"), sizeof(band.selected));
		dock_json *av = dock_json_member(b, "available");
		if (dock_json_is_type(av, DOCK_JSON_ARRAY)) {
			size_t n = dock_json_array_length(av);
			for (size_t i = 0; i < n && band.available_count < TAM_ARRAY_LEN(band.available); i++) {
				dock_json *item = dock_json_array_get_idx(av, i);
				if (!dock_json_is_type(item, DOCK_JSON_STRING))
					continue;
				dock_copy(band.available[band.available_count],
					dock_json_get_string(item), sizeof(band.available[0]));
				band.available_count++;
			}
		}
	}
	dock_copy(dns_provider, dock_json_str(doc, "dns", "DHCP"), sizeof(dns_provider));
	wifi_station = dock_json_get_boolean(dock_json_member(doc, "wifi_station")) ||
		dock_json_member(doc, "wifi_station") == NULL;
	dock_json *we = dock_json_member(doc, "wifi_enabled");
	wifi_enabled = we ? dock_json_get_boolean(we) : true;
	dock_json *nm = dock_json_member(doc, "nm_available");
	nm_available = nm ? dock_json_get_boolean(nm) : true;
	clear_wifi();
	if (!wifi_nets)
		wifi_nets = dock_list_new(free_wifi_net);
	dock_json *nets = dock_json_member(doc, "networks");
	if (dock_json_is_type(nets, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(nets);
		for (size_t i = 0; i < n && i < WIFI_LIST_LIMIT; i++) {
			dock_json *row = dock_json_array_get_idx(nets, i);
			if (!dock_json_is_type(row, DOCK_JSON_OBJECT))
				continue;
			struct wifi_net *net = calloc(1, sizeof(struct wifi_net));
			dock_copy(net->ssid, dock_json_str(row, "ssid", ""), sizeof(net->ssid));
			net->strength = (int)dock_json_num(row, "signal", 0);
			dock_copy(net->security, dock_json_str(row, "security", ""), sizeof(net->security));
			net->connected = dock_json_get_boolean(dock_json_member(row, "connected"));
			net->known = dock_json_get_boolean(dock_json_member(row, "known"));
			dock_list_add(wifi_nets, net);
		}
		dock_list_sort(wifi_nets, cmp_wifi);
	}
	apply_throughput(&details);
	apply_ping(&details);
	dock_json_put(doc);
	publish();
	return true;
}

/* ---------- live helpers ---------- */

static void render_panel(void);
static void poll_status(void);
static void wifi_display_name(char out[256], const uint8_t ssid[32], size_t len);

static void apply_wifi_link(void)
{
	if (strcmp(status.kind, "wifi") || !nm_iface[0] || strcmp(route_iface, nm_iface))
		return;
	for (size_t i = 0; wifi_nets && i < wifi_nets->len; ++i) {
		const struct wifi_net *net = wifi_nets->data[i];
		if (!net->connected)
			continue;
		wifi_display_name(status.label, net->ap.ssid, net->ap.ssid_len);
		status.strength = net->ap.strength;
		snprintf(status.frequency, sizeof status.frequency, "%u", net->ap.frequency);
		return;
	}
}

static void route_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_STATUS);
	if (!res)
		return;
	dock_json *routes = !res->exit_code && !res->truncated ?
		dock_json_parse_strict(res->stdout_buf, res->stdout_len, DOCK_JSON_ARRAY) : NULL;
	const char *iface = dock_json_str(dock_json_array_get_idx(routes, 0), "dev", "");
	memset(&status, 0, sizeof status);
	status.strength = -1;
	dock_copy(route_iface, iface, sizeof route_iface);
	if (route_iface[0] && !strchr(route_iface, '/')) {
		DOCK_OWNED(char) *wireless = dock_format("/sys/class/net/%s/wireless", route_iface);
		dock_copy(status.kind, wireless && !access(wireless, F_OK) ? "wifi" : "ethernet",
			sizeof status.kind);
		dock_copy(status.label, route_iface, sizeof status.label);
		apply_wifi_link();
	} else {
		dock_copy(status.kind, "disconnected", sizeof status.kind);
		memset(&details, 0, sizeof details);
		apply_throughput(NULL);
		apply_ping(NULL);
	}
	dock_json_put(routes);
	publish();
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void status_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_STATUS);
	if (!res || res->exit_code != 0 || !res->stdout_buf)
		return;
	DOCK_OWNED(char) *raw = strndup(res->stdout_buf, res->stdout_len);
	parse_network_status(raw, &status);
	if (!strcmp(status.kind, "disconnected")) {
		memset(&details, 0, sizeof(details));
		apply_throughput(NULL);
		apply_ping(NULL);
	}
	publish();
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void details_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_DETAILS);
	if (!res)
		return;
	DOCK_OWNED(char) *raw = res->stdout_buf ?
		strndup(res->stdout_buf, res->stdout_len) : dock_duplicate("");
	struct details_info next;
	parse_details(raw, &next);
	bool band_busy = open_panel && open_panel->pending_band[0];
	if (band_busy && !next.present)
		return;
	details = next;
	dock_copy(route_iface, details.iface, sizeof route_iface);
	if (details.present) {
		if (!strcmp(details.type, "wifi") || !strcmp(details.type, "ethernet"))
			dock_copy(status.kind, details.type, sizeof(status.kind));
		if (details.ssid[0])
			dock_copy(status.label, details.ssid, sizeof(status.label));
		else if (details.iface[0])
			dock_copy(status.label, details.iface, sizeof(status.label));
	} else if (!band_busy) {
		dock_copy(status.kind, "disconnected", sizeof(status.kind));
		status.label[0] = '\0';
		status.strength = -1;
	}
	apply_wifi_link();
	apply_throughput(&details);
	apply_ping(&details);
	publish();
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void band_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_BAND);
	if (!res || res->exit_code != 0)
		return;
	DOCK_OWNED(char) *raw = res->stdout_buf ?
		strndup(res->stdout_buf, res->stdout_len) : dock_duplicate("");
	if (!*raw)
		return;
	parse_band_status(raw, &band);
	if (open_panel && open_panel->pending_band[0] &&
	    !strcmp(open_panel->pending_band, band.selected))
		open_panel->pending_band[0] = '\0';
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void dns_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_DNS);
	if (!res || res->exit_code != 0 || !res->stdout_buf)
		return;
	DOCK_OWNED(char) *raw = strndup(res->stdout_buf, res->stdout_len);
	dock_strip(raw);
	if (*raw)
		dock_copy(dns_provider, raw, sizeof(dns_provider));
	if (open_panel && open_panel->pending_dns[0])
		open_panel->pending_dns[0] = '\0';
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void wifi_display_name(char out[256], const uint8_t ssid[32], size_t len)
{
	char candidate[33] = {0};
	memcpy(candidate, ssid, len);
	bool plain = strlen(candidate) == len && dbus_validate_utf8(candidate, NULL);
	for (size_t i = 0; plain && i < len; ++i)
		plain = ssid[i] >= 0x20 && ssid[i] != 0x7f && ssid[i] != '\\';
	if (plain) {
		strcpy(out, candidate);
		return;
	}
	for (size_t i = 0; i < len; ++i)
		snprintf(out + 4 * i, 5, "\\x%02x", ssid[i]);
}

static void wifi_changed(const struct dock_wifi_state *state)
{
	nm_available = state->available;
	wifi_station = state->station;
	wifi_enabled = state->radio;
	dock_copy(nm_iface, state->interface, sizeof nm_iface);
	dock_list *next = dock_list_new(free_wifi_net);
	static const char *const security[] = {
		[DOCK_WIFI_OPEN] = "open", [DOCK_WIFI_OWE] = "OWE",
		[DOCK_WIFI_PSK] = "WPA-PSK", [DOCK_WIFI_SAE] = "SAE", [DOCK_WIFI_OTHER] = "Secured"
	};
	for (size_t i = 0; i < state->count; ++i) {
		const struct dock_wifi_ap *ap = &state->aps[i];
		struct wifi_net *net = calloc(1, sizeof(struct wifi_net));
		net->ap = *ap;
		net->strength = ap->strength;
		net->connected = ap->connected;
		net->known = ap->profile[0] || ap->connected;
		strcpy(net->security, security[ap->security]);
		wifi_display_name(net->ssid, ap->ssid, ap->ssid_len);
		for (size_t j = 0; j < state->count; ++j) {
			if (i != j && state->aps[j].ssid_len == ap->ssid_len &&
			    !memcmp(state->aps[j].ssid, ap->ssid, ap->ssid_len)) {
				size_t len = strlen(net->ssid);
				snprintf(net->ssid + len, sizeof net->ssid - len, " (%s)", net->security);
				break;
			}
		}
		dock_list_add(next, net);
	}
	DOCK_CLEAR(&wifi_nets, dock_list_free);
	wifi_nets = next;
	dock_list_sort(wifi_nets, cmp_wifi);
	apply_wifi_link();
	publish();
	if (open_panel && !open_panel->pass_entry)
		render_panel();
}

static void wifi_action_done(bool success)
{
	if (open_panel && open_panel->action_kind[0]) {
		if (!success) {
			dock_copy(open_panel->failure_key, open_panel->action_key,
				sizeof(open_panel->failure_key));
			dock_copy(open_panel->failure_reason, "Connection failed",
				sizeof(open_panel->failure_reason));
		} else {
			open_panel->failure_key[0] = 0;
			open_panel->failure_reason[0] = 0;
			open_panel->password_key[0] = 0;
		}
		open_panel->action_key[0] = 0;
		open_panel->action_kind[0] = 0;
	}
	poll_status();
	if (open_panel)
		render_panel();
}

static void qr_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	clear_job(JOB_QR);
	free_qr();
	if (!res || res->exit_code != 0 || !res->stdout_buf)
		return;
	DOCK_OWNED(char) *raw = strndup(res->stdout_buf, res->stdout_len);
	DOCK_OWNED(string_list) lines = dock_split(raw, "\n", -1);
	dock_list *rows = dock_list_new(NULL);
	for (size_t i = 0; lines[i]; i++) {
		if (dock_has_prefix(lines[i], "meta\t")) {
			DOCK_OWNED(string_list) parts = dock_split(lines[i], "\t", 4);
			if (parts[1])
				dock_copy(qr.meta_iface, parts[1], sizeof(qr.meta_iface));
			if (parts[2])
				dock_copy(qr.meta_security, parts[2], sizeof(qr.meta_security));
			if (parts[3])
				dock_copy(qr.meta_ssid, parts[3], sizeof(qr.meta_ssid));
			continue;
		}
		if (!*lines[i])
			continue;
		bool bits = true;
		for (const char *p = lines[i]; *p; p++)
			if (*p != '0' && *p != '1') {
				bits = false;
				break;
			}
		if (!bits)
			continue;
		dock_list_add(rows, dock_duplicate(lines[i]));
		if (!qr.cols)
			qr.cols = strlen(lines[i]);
	}
	qr.rows_n = rows->len;
	qr.rows = (char **)dock_list_take(rows);
	if (open_panel) {
		open_panel->show_qr = qr.rows_n > 0;
		render_panel();
	}
}

static void speed_done(tam_exec_result_t *res, void *data)
{
	const char *which = data;
	clear_job(JOB_SPEED);
	if (open_panel)
		open_panel->speed_running = false;
	if (!res || !res->stdout_buf || !open_panel)
		return;
	DOCK_OWNED(char) *raw = strndup(res->stdout_buf, res->stdout_len);
	dock_strip(raw);
	/* last numeric line */
	DOCK_OWNED(string_list) lines = dock_split(raw, "\n", -1);
	double last = NAN;
	for (size_t i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		char *end = NULL;
		double v = strtod(lines[i], &end);
		if (end != lines[i] && isfinite(v))
			last = v;
	}
	if (!isfinite(last))
		return;
	if (which && !strcmp(which, "up")) {
		open_panel->speed_up = last;
		open_panel->speed_has_up = true;
	} else {
		open_panel->speed_down = last;
		open_panel->speed_has_down = true;
	}
	render_panel();
}

static bool start_helper(enum job_kind kind, const char *const argv_tail[],
	tam_exec_done_fn done, void *data, int timeout_ms, const void *input, size_t input_len)
{
	if (jobs[kind] || offline)
		return false;
	bump_spawn();
	DOCK_OWNED(string_list) env = closed_env_argv();
	dock_list *argv = dock_list_new(NULL);
	for (size_t i = 0; env[i]; i++)
		dock_list_add(argv, env[i]);
	for (size_t i = 0; argv_tail[i]; i++)
		dock_list_add(argv, (char *)argv_tail[i]);
	dock_list_add(argv, NULL);
	tam_exec_opts_t opts = {
		.timeout_ms = timeout_ms,
		.max_output = OUTPUT_LIMIT,
		.input = input,
		.input_len = input_len
	};
	jobs[kind] = tam_exec_start(atom_main_loop(), (const char *const *)argv->data,
		&opts, done, data);
	dock_list_free(argv);
	return jobs[kind] != NULL;
}

static void poll_status(void)
{
	if (offline || !enabled)
		return;
	if (nm_available) {
		const char *route[] = { "/usr/bin/ip", "-j", "route", "get", "1.1.1.1", NULL };
		start_helper(JOB_STATUS, route, route_done, NULL, 3000, NULL, 0);
		return;
	}
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-status");
	const char *argv[] = { helper ? helper : "tam-network-status", NULL };
	start_helper(JOB_STATUS, argv, status_done, NULL, 5000, NULL, 0);
}

static void poll_details(void)
{
	if (offline || !enabled)
		return;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-status");
	const char *argv[] = { helper ? helper : "tam-network-status", "--verbose", NULL };
	start_helper(JOB_DETAILS, argv, details_done, NULL, 4000, NULL, 0);
}

static void poll_band(void)
{
	if (offline || !enabled)
		return;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-band");
	const char *argv[] = { helper ? helper : "tam-network-band", NULL };
	start_helper(JOB_BAND, argv, band_done, NULL, 4000, NULL, 0);
}

static void poll_dns(void)
{
	if (offline || !enabled)
		return;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-dns");
	const char *argv[] = { helper ? helper : "tam-dns", NULL };
	start_helper(JOB_DNS, argv, dns_done, NULL, 4000, NULL, 0);
}

static void poll_wifi_list(bool rescan)
{
	if (!offline && enabled)
		network_bus_refresh(rescan);
}

static bool status_tick(void *unused)
{
	(void)unused;
	if (!enabled)
		return false;
	if (offline) {
		load_fixture();
		return true;
	}
	poll_status();
	return true;
}

static bool details_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (offline) {
		load_fixture();
		render_panel();
		return true;
	}
	poll_details();
	poll_dns();
	poll_wifi_list(false);
	return true;
}

static bool band_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (!offline)
		poll_band();
	return true;
}

/* ---------- panel actions ---------- */

static void free_copy_text(atom_widget *widget, void *data)
{
	(void)widget;
	free(data);
}

static void copy_clicked(atom_widget *button, void *unused)
{
	(void)unused;
	const char *text = atom_data_get(button);
	if (text && *text && strcmp(text, "--") != 0)
		atom_clipboard_set(button, text);
}

static atom_widget *detail_row(atom_widget *parent, const char *label, const char *value,
	bool urgent, bool copyable)
{
	atom_widget *row = atom_box_add(parent, ATOM_HORIZONTAL);
	if (!row)
		return NULL;
	atom_box_padding_set(row, 0);
	atom_widget *lbl = atom_label_add(row, label);
	atom_expand(lbl, 1, 0);
	atom_style(lbl, "muted");
	const char *text = value && *value ? value : "--";
	atom_widget *val = atom_button_add(row, text);
	if (val) {
		atom_style(val, urgent ? "danger" : "flat");
		if (copyable) {
			char *copy = dock_duplicate(text);
			atom_data_set(val, copy);
			atom_on(val, ATOM_DESTROY, free_copy_text, copy);
			atom_on(val, ATOM_CLICKED, copy_clicked, NULL);
		}
	}
	return val;
}

static void free_ssid(atom_widget *widget, void *data)
{
	(void)widget;
	free(data);
}

static void set_band(atom_widget *button, void *data)
{
	(void)button;
	const char *choice = data;
	if (!choice || offline)
		return;
	if (open_panel)
		dock_copy(open_panel->pending_band, choice, sizeof(open_panel->pending_band));
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-band");
	const char *argv[] = { helper ? helper : "tam-network-band", choice, NULL };
	start_helper(JOB_BAND, argv, band_done, NULL, 20000, NULL, 0);
	if (open_panel)
		render_panel();
}

static void set_dns(atom_widget *button, void *data)
{
	(void)button;
	const char *provider = data;
	if (!provider)
		return;
	if (!strcmp(provider, "Custom")) {
		DOCK_OWNED(char) *helper = dock_tam_helper("tam-launch-terminal");
		DOCK_OWNED(char) *dns = dock_tam_helper("tam-dns");
		const char *argv[] = {
			helper ? helper : "tam-launch-terminal",
			dns ? dns : "tam-dns", "Custom", NULL
		};
		tam_spawn_detached(argv);
		return;
	}
	if (offline) {
		dock_copy(dns_provider, provider, sizeof(dns_provider));
		if (open_panel)
			render_panel();
		return;
	}
	if (open_panel)
		dock_copy(open_panel->pending_dns, provider, sizeof(open_panel->pending_dns));
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-dns");
	const char *argv[] = { helper ? helper : "tam-dns", provider, NULL };
	start_helper(JOB_DNS, argv, dns_done, NULL, 10000, NULL, 0);
	if (open_panel)
		render_panel();
}

static void toggle_radio(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (offline) {
		wifi_enabled = !wifi_enabled;
		if (open_panel)
			render_panel();
		return;
	}
	if (!network_bus_toggle(!wifi_enabled))
		atom_tooltip_show(button, "Wi-Fi radio is unavailable");
}

static void show_qr(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (offline) {
		if (open_panel) {
			open_panel->show_qr = true;
			render_panel();
		}
		return;
	}
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-qr");
	const char *argv[] = { helper ? helper : "tam-network-qr", "--meta", NULL };
	start_helper(JOB_QR, argv, qr_done, NULL, 10000, NULL, 0);
}

static void run_speed(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (!open_panel || open_panel->speed_running)
		return;
	if (offline) {
		open_panel->speed_down = 94.2;
		open_panel->speed_up = 21.5;
		open_panel->speed_has_down = open_panel->speed_has_up = true;
		render_panel();
		return;
	}
	open_panel->speed_running = true;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-network-speedtest");
	const char *argv[] = { helper ? helper : "tam-network-speedtest", "down", NULL };
	start_helper(JOB_SPEED, argv, speed_done, (void *)"down", 60000, NULL, 0);
	render_panel();
}

void network_show_qr(void)
{
	show_qr(NULL, NULL);
}

void network_speed_test(void)
{
	run_speed(NULL, NULL);
}

static void hide_qr(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (open_panel) {
		open_panel->show_qr = false;
		free_qr();
		render_panel();
	}
}

static void draw_qr(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)canvas;
	(void)data;
	atom_draw_clear(s, area);
	if (!qr.rows_n || !qr.cols)
		return;
	int cell = QR_CELL;
	int ox = area.x + (area.w - (int)qr.cols * cell) / 2;
	int oy = area.y + (area.h - (int)qr.rows_n * cell) / 2;
	atom_color black = ATOM_RGB(0, 0, 0);
	atom_color white = ATOM_RGB(255, 255, 255);
	atom_draw_fill(s, area, white);
	for (size_t y = 0; y < qr.rows_n; y++) {
		const char *row = qr.rows[y];
		for (size_t x = 0; x < qr.cols && row[x]; x++) {
			if (row[x] != '1')
				continue;
			atom_draw_fill(s, (struct atom_rect){
				ox + (int)x * cell, oy + (int)y * cell, cell, cell
			}, black);
		}
	}
}

static const char *wifi_key(const struct wifi_net *net)
{
	return net->ap.path[0] ? net->ap.path : net->ssid;
}

static void wifi_connect(atom_widget *button, void *data)
{
	(void)button;
	char *ssid = data;
	if (!ssid || !open_panel || open_panel->action_kind[0])
		return;
	struct wifi_net *target = NULL;
	for (size_t i = 0; wifi_nets && i < wifi_nets->len; i++) {
		struct wifi_net *n = (wifi_nets)->data[i];
		if (!strcmp(wifi_key(n), ssid)) {
			target = n;
			break;
		}
	}
	if (!target)
		return;
	if (target->connected) {
		dock_copy(open_panel->action_key, ssid, sizeof(open_panel->action_key));
		dock_copy(open_panel->action_kind, "disconnect", sizeof(open_panel->action_kind));
		if (offline) {
			target->connected = false;
			open_panel->action_kind[0] = '\0';
			render_panel();
			return;
		}
		if (!network_bus_action(&target->ap, "disconnect", NULL, wifi_action_done))
			wifi_action_done(false);
		else
			render_panel();
		return;
	}
	bool needs = requires_credentials(target->security);
	if (needs && !target->known && strcmp(open_panel->password_key, ssid) != 0) {
		dock_copy(open_panel->password_key, ssid, sizeof(open_panel->password_key));
		render_panel();
		return;
	}
	dock_copy(open_panel->action_key, ssid, sizeof(open_panel->action_key));
	dock_copy(open_panel->action_kind, "connect", sizeof(open_panel->action_kind));
	if (offline) {
		for (size_t i = 0; i < wifi_nets->len; i++)
			((struct wifi_net *)(wifi_nets)->data[i])->connected = false;
		target->connected = true;
		target->known = true;
		dock_copy(status.kind, "wifi", sizeof(status.kind));
		dock_copy(status.label, target->ssid, sizeof(status.label));
		open_panel->action_kind[0] = '\0';
		open_panel->password_key[0] = '\0';
		publish();
		render_panel();
		return;
	}
	const char *password = open_panel->pass_entry ?
		atom_entry_text_get(open_panel->pass_entry) : NULL;
	bool started = network_bus_action(&target->ap, "connect", password, wifi_action_done);
	if (open_panel->pass_entry)
		atom_entry_text_set(open_panel->pass_entry, "");
	if (!started)
		wifi_action_done(false);
	else
		render_panel();
}

static void wifi_forget(atom_widget *button, void *data)
{
	(void)button;
	char *ssid = data;
	if (!ssid || !open_panel || open_panel->action_kind[0])
		return;
	dock_copy(open_panel->action_key, ssid, sizeof(open_panel->action_key));
	dock_copy(open_panel->action_kind, "forget", sizeof(open_panel->action_kind));
	if (offline) {
		for (size_t i = 0; wifi_nets && i < wifi_nets->len; ) {
			struct wifi_net *n = (wifi_nets)->data[i];
			if (!strcmp(n->ssid, ssid) && n->known && !n->connected)
				dock_list_remove_at(wifi_nets, i);
			else
				i++;
		}
		open_panel->action_kind[0] = '\0';
		render_panel();
		return;
	}
	for (size_t i = 0; wifi_nets && i < wifi_nets->len; ++i) {
		struct wifi_net *net = (wifi_nets)->data[i];
		if (!strcmp(wifi_key(net), ssid) && network_bus_action(&net->ap,
		    "forget", NULL, wifi_action_done)) {
			render_panel();
			return;
		}
	}
	wifi_action_done(false);
}

static void confirm_password(atom_widget *button, void *unused)
{
	(void)unused;
	if (!open_panel || !open_panel->password_key[0])
		return;
	wifi_connect(button, open_panel->password_key);
}

static void cancel_password(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (!open_panel)
		return;
	open_panel->password_key[0] = '\0';
	if (open_panel->pass_entry)
		atom_entry_text_set(open_panel->pass_entry, "");
	if (open_panel->ident_entry)
		atom_entry_text_set(open_panel->ident_entry, "");
	render_panel();
}

static bool phrase_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	open_panel->phrase_index++;
	if (open_panel->phrase_label && strcmp(status.kind, "disconnected") != 0) {
		DOCK_OWNED(char) *phrase = dock_duplicate(
			phrases[open_panel->phrase_index % TAM_ARRAY_LEN(phrases)]);
		for (char *p = phrase; *p; p++)
			*p = (char)ascii_upper(*p);
		atom_label_text_set(open_panel->phrase_label, phrase);
	}
	return true;
}

static void render_panel(void)
{
	if (!open_panel)
		return;
	open_panel->pass_entry = NULL;
	open_panel->ident_entry = NULL;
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
	atom_min_size(col, 420, 0);

	bool connected = strcmp(status.kind, "disconnected") != 0 &&
		(details.present || status.label[0]);
	bool is_wifi = !strcmp(status.kind, "wifi");
	bool is_eth = !strcmp(status.kind, "ethernet");
	bool band_busy = open_panel->pending_band[0] != '\0';
	const char *band_effective = band_busy ? open_panel->pending_band : band.selected;
	bool band_pinned = band_effective && strcmp(band_effective, "auto") != 0;
	bool can_band = (is_wifi || band_busy) &&
		(band.available_count > 1 || band_pinned);
	bool can_share = is_wifi && details.present;
	bool can_speed = details.present || (connected && status.label[0]);
	bool can_toggle = nm_available && wifi_station;

	/* Hero */
	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon = atom_label_add(hero, network_label());
	if (!nm_available)
		atom_style(icon, "muted");
	else
		atom_style(icon, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);

	DOCK_OWNED(char) *title = NULL;
	if (!connected) {
		title = dock_duplicate(details.iface[0] ? details.iface : "Disconnected");
	} else if (is_eth) {
		DOCK_OWNED(char) *spd = format_header_speed(details.speed);
		const char *name = details.iface[0] ? details.iface :
			(status.label[0] ? status.label : "Ethernet");
		title = (spd && *spd) ? dock_format("%s (%s)", name, spd) : dock_duplicate(name);
	} else {
		title = dock_duplicate(details.ssid[0] ? details.ssid :
			(status.label[0] ? status.label : "Wi-Fi"));
	}
	atom_widget *title_l = atom_label_add(hero_text, title);
	atom_style(title_l, "title");

	DOCK_OWNED(char) *meta = NULL;
	if (!connected) {
		meta = dock_duplicate("NOT CONNECTED");
	} else {
		meta = dock_duplicate(phrases[open_panel->phrase_index % TAM_ARRAY_LEN(phrases)]);
		for (char *p = meta; *p; p++)
			*p = (char)ascii_upper(*p);
	}
	open_panel->phrase_label = atom_label_add(hero_text, meta);
	atom_style(open_panel->phrase_label, "muted");

	atom_widget *actions = atom_box_add(hero, ATOM_HORIZONTAL);
	atom_box_padding_set(actions, 0);
	atom_box_spacing_set(actions, 4);
	if (can_share) {
		atom_widget *qr_btn = dock_button_add(actions, "\xf3\xb0\x90\xb2", show_qr, NULL);
		if (qr_btn)
			atom_tooltip_set(qr_btn, "Show QR code");
	}
	if (can_speed) {
		atom_widget *sp = dock_button_add(actions, "\xf3\xb0\x93\x85", run_speed, NULL);
		if (sp)
			atom_tooltip_set(sp, "Run a speed test");
	}
	if (can_toggle) {
		atom_widget *tog = dock_button_add(actions, wifi_enabled ? "Wi-Fi on" : "Wi-Fi off",
			toggle_radio, NULL);
		if (tog)
			atom_tooltip_set(tog, wifi_enabled ? "Turn Wi-Fi off" : "Turn Wi-Fi on");
	}

	if (open_panel->show_qr) {
		atom_separator_add(col);
		atom_widget *qh = atom_label_add(col, qr.meta_ssid[0] ? qr.meta_ssid : "Wi-Fi QR");
		atom_style(qh, "heading");
		int side = (int)(qr.cols ? qr.cols : 33) * QR_CELL + 16;
		atom_widget *canvas = atom_canvas_add(col, draw_qr, NULL);
		if (canvas)
			atom_min_size(canvas, side, side);
		dock_button_add(col, "Hide QR", hide_qr, NULL);
	}

	if (open_panel->speed_has_down || open_panel->speed_has_up || open_panel->speed_running) {
		atom_separator_add(col);
		atom_widget *sh = atom_label_add(col, "SPEED TEST");
		atom_style(sh, "heading");
		if (open_panel->speed_running)
			atom_label_add(col, "Running…");
		if (open_panel->speed_has_down) {
			DOCK_OWNED(char) *d = dock_format("Download %.1f Mbps", open_panel->speed_down);
			atom_label_add(col, d);
		}
		if (open_panel->speed_has_up) {
			DOCK_OWNED(char) *u = dock_format("Upload %.1f Mbps", open_panel->speed_up);
			atom_label_add(col, u);
		}
	}

	/* Details */
	if (details.present) {
		atom_separator_add(col);
		atom_widget *grid = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(grid, 0);
		atom_box_spacing_set(grid, 16);
		atom_widget *left = atom_box_add(grid, ATOM_VERTICAL);
		atom_expand(left, 1, 0);
		atom_box_padding_set(left, 0);
		atom_box_spacing_set(left, 3);
		atom_widget *right = atom_box_add(grid, ATOM_VERTICAL);
		atom_expand(right, 1, 0);
		atom_box_padding_set(right, 0);
		atom_box_spacing_set(right, 3);

		DOCK_OWNED(char) *ping = format_ping_latency(internet_latency, has_internet_ping);
		DOCK_OWNED(char) *loss = format_packet_loss(packet_loss, has_internet_ping);
		DOCK_OWNED(char) *rxr = has_transfer_stats ? format_rate(download_rate) : dock_duplicate("--");
		DOCK_OWNED(char) *txr = has_transfer_stats ? format_rate(upload_rate) : dock_duplicate("--");
		DOCK_OWNED(char) *rxb = has_transfer_stats ? format_bytes(details.rx_bytes) : dock_duplicate("--");
		DOCK_OWNED(char) *txb = has_transfer_stats ? format_bytes(details.tx_bytes) : dock_duplicate("--");
		bool loss_urgent = has_internet_ping && packet_loss > 0;
		detail_row(left, "Ping", ping, false, false);
		detail_row(left, "Packet Loss", loss, loss_urgent, false);
		detail_row(left, "Receiving", rxr, false, false);
		detail_row(left, "Sending", txr, false, false);
		detail_row(right, "Downloaded", rxb, false, false);
		detail_row(right, "Uploaded", txb, false, false);
		detail_row(right, "IP Address", details.ip[0] ? details.ip : "--", false, true);
		detail_row(right, "Gateway", details.gateway[0] ? details.gateway : "--", false, true);
	}

	/* Band */
	if (can_band) {
		atom_separator_add(col);
		DOCK_OWNED(char) *btitle = band_section_title(band_effective, band.band);
		atom_widget *bh = atom_label_add(col, btitle);
		atom_style(bh, "heading");
		atom_widget *brows = atom_box_add(col, ATOM_HORIZONTAL);
		atom_box_padding_set(brows, 0);
		atom_box_spacing_set(brows, 6);
		atom_widget *auto_btn = dock_button_add(brows, "AUTOMATIC", set_band, (void *)"auto");
		if (auto_btn) {
			atom_style(auto_btn, !band_pinned ? "accent" : "flat");
			DOCK_OWNED(char) *tip = band_tooltip("auto");
			atom_tooltip_set(auto_btn, tip);
		}
		if (band_pinned) {
			for (size_t i = 0; i < band.available_count; i++) {
				DOCK_OWNED(char) *lab = band_label(band.available[i]);
				atom_widget *pill = dock_button_add(brows, lab, set_band,
					(void *)band.available[i]);
				if (pill) {
					bool sel = !strcmp(band_effective, band.available[i]);
					bool live = !strcmp(band.band, band.available[i]);
					atom_style(pill, sel ? "accent" : (live ? "flat" : "flat"));
					DOCK_OWNED(char) *tip = band_tooltip(band.available[i]);
					atom_tooltip_set(pill, tip);
				}
			}
		}
	}

	/* DNS */
	atom_separator_add(col);
	atom_widget *dh = atom_label_add(col, "DNS PROVIDER");
	atom_style(dh, "heading");
	atom_widget *drow = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(drow, 0);
	atom_box_spacing_set(drow, 6);
	const char *providers[] = { "DHCP", "Cloudflare", "Google", "Custom" };
	const char *active_dns = open_panel->pending_dns[0] ? open_panel->pending_dns : dns_provider;
	for (size_t i = 0; i < TAM_ARRAY_LEN(providers); i++) {
		atom_widget *btn = dock_button_add(drow, providers[i], set_dns, (void *)providers[i]);
		if (btn) {
			atom_expand(btn, 1, 0);
			atom_style(btn, dock_ascii_compare(active_dns, providers[i]) == 0 ?
				"accent" : "flat");
		}
	}

	/* Wi-Fi list */
	if (wifi_station) {
		atom_separator_add(col);
		atom_widget *wh = atom_label_add(col,
			network_bus_scanning() ? "SCANNING WI-FI…" : "WI-FI NETWORKS");
		atom_style(wh, "heading");
		if (wifi_nets) {
			for (size_t i = 0; i < wifi_nets->len; i++) {
				struct wifi_net *net = (wifi_nets)->data[i];
				const char *sec = wifi_section_title(wifi_nets, i);
				if (*sec) {
					atom_widget *st = atom_label_add(col, sec);
					atom_style(st, "muted");
				}
				atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
				atom_box_padding_set(row, 0);
				atom_box_spacing_set(row, 8);
				atom_widget *sig = atom_label_add(row, wifi_icon_for(net->strength));
				(void)sig;
				atom_widget *text = atom_box_add(row, ATOM_VERTICAL);
				atom_expand(text, 1, 0);
				atom_box_padding_set(text, 0);
				atom_box_spacing_set(text, 1);
				const char *name = net->ssid[0] ? net->ssid : "Hidden";
				char *ssid_copy = dock_duplicate(wifi_key(net));
				atom_widget *name_btn = dock_button_add(text, name, wifi_connect, ssid_copy);
				if (name_btn) {
					atom_style(name_btn, net->connected ? "accent" : "flat");
					atom_on(name_btn, ATOM_DESTROY, free_ssid, ssid_copy);
				} else {
					free(ssid_copy);
				}
				const char *sub = NULL;
				DOCK_OWNED(char) *sub_owned = NULL;
				if (open_panel->action_key[0] &&
				    !strcmp(open_panel->action_key, wifi_key(net))) {
					if (!strcmp(open_panel->action_kind, "connect"))
						sub = "Connecting…";
					else if (!strcmp(open_panel->action_kind, "disconnect"))
						sub = "Disconnecting…";
					else if (!strcmp(open_panel->action_kind, "forget"))
						sub = "Forgetting…";
				} else if (open_panel->failure_key[0] &&
					   !strcmp(open_panel->failure_key, wifi_key(net))) {
					sub = open_panel->failure_reason;
				} else if (net->connected) {
					sub = "Connected";
				}
				if (sub) {
					atom_widget *sl = atom_label_add(text, sub);
					atom_style(sl, "muted");
				}
				if (requires_credentials(net->security)) {
					atom_widget *lock = atom_label_add(row, "\xf3\xb0\x8c\xbe");
					atom_style(lock, "muted");
				}
				if (can_forget_network(net)) {
					char *forget_ssid = dock_duplicate(wifi_key(net));
					atom_widget *fg = dock_button_add(row, "\xf3\xb0\x85\x99",
						wifi_forget, forget_ssid);
					if (fg) {
						atom_tooltip_set(fg, "Forget network");
						atom_on(fg, ATOM_DESTROY, free_ssid, forget_ssid);
					} else {
						free(forget_ssid);
					}
				}
				if (open_panel->password_key[0] &&
				    !strcmp(open_panel->password_key, wifi_key(net))) {
					atom_widget *prompt = atom_box_add(col, ATOM_VERTICAL);
					atom_box_padding_set(prompt, 4);
					atom_box_spacing_set(prompt, 4);
					open_panel->pass_entry = atom_entry_add(prompt);
					if (open_panel->pass_entry)
						atom_entry_placeholder_set(open_panel->pass_entry,
							"Passphrase");
					atom_widget *prow = atom_box_add(prompt, ATOM_HORIZONTAL);
					atom_box_spacing_set(prow, 6);
					dock_button_add(prow, "\xf3\xb0\x84\xac", confirm_password, NULL);
					dock_button_add(prow, "Cancel", cancel_password, NULL);
				}
			}
		}
	}

	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.network v" NETWORK_VERSION);
	atom_style(ver, "muted");
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->details_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->details_timer);
	if (view->band_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->band_timer);
	if (view->phrase_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->phrase_timer);
	if (open_panel == view)
		open_panel = NULL;
	free(view);
}

bool network_panel(atom_widget *parent, void (*close_cb)(void))
{
	if (!parent) {
		if (open_panel)
			render_panel();
		return open_panel != NULL;
	}
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	struct panel_view *view = calloc(1, sizeof(struct panel_view));
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	if (offline)
		load_fixture();
	else {
		poll_details();
		poll_band();
		poll_dns();
			poll_wifi_list(true);
	}
	render_panel();
	view->details_timer = atom_loop_timer(atom_main_loop(), DETAILS_POLL_MS, details_tick, NULL);
	view->band_timer = atom_loop_timer(atom_main_loop(), BAND_POLL_MS, band_tick, NULL);
	view->phrase_timer = atom_loop_timer(atom_main_loop(), PHRASE_MS, phrase_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void network_refresh(void)
{
	if (offline) {
		load_fixture();
	} else {
		poll_status();
		if (open_panel) {
			poll_details();
			poll_band();
			poll_wifi_list(true);
		}
	}
	if (open_panel)
		render_panel();
}

const char *network_label(void)
{
	if (!glyph_buf[0])
		dock_copy(glyph_buf, NETWORK_GLYPH_DISCONNECTED, sizeof(glyph_buf));
	return glyph_buf;
}

const char *network_tooltip(void)
{
	return tooltip ? tooltip : "Disconnected\n\ntamlinux.network v" NETWORK_VERSION;
}

void network_update(dock_json *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = dock_strcmp(getenv("TAMLINUX_NETWORK_OFFLINE"), "1") == 0;
	if (enabled && !offline)
		network_bus_start(wifi_changed);
	else
		network_bus_stop();
	if (!enabled) {
		if (status_timer) {
			atom_loop_timer_cancel(atom_main_loop(), status_timer);
			status_timer = 0;
		}
		for (int i = 0; i <= JOB_SPEED; i++)
			clear_job(i);
		return;
	}
	if (!was) {
		if (offline) {
			load_fixture();
		} else {
			poll_status();
			if (!status_timer && atom_main_loop())
				status_timer = atom_loop_timer(atom_main_loop(), STATUS_POLL_MS,
					status_tick, NULL);
		}
	}
}

void network_start(void (*changed)(void))
{
	nm_available = false;
	nm_iface[0] = route_iface[0] = 0;
	changed_cb = changed;
	offline = dock_strcmp(getenv("TAMLINUX_NETWORK_OFFLINE"), "1") == 0;
	spawn_count_env = dock_duplicate(getenv("TAMLINUX_NETWORK_SPAWN_COUNT"));
	memset(&status, 0, sizeof(status));
	dock_copy(status.kind, "disconnected", sizeof(status.kind));
	status.strength = -1;
	dock_copy(dns_provider, "DHCP", sizeof(dns_provider));
	dock_copy(band.selected, "auto", sizeof(band.selected));
	dock_copy(glyph_buf, NETWORK_GLYPH_DISCONNECTED, sizeof(glyph_buf));
	if (!wifi_nets)
		wifi_nets = dock_list_new(free_wifi_net);
	if (offline)
		load_fixture();
	else
		publish();
}

void network_stop(void)
{
	network_bus_stop();
	if (status_timer) {
		atom_loop_timer_cancel(atom_main_loop(), status_timer);
		status_timer = 0;
	}
	for (int i = 0; i <= JOB_SPEED; i++)
		clear_job(i);
	DOCK_CLEAR(&wifi_nets, dock_list_free);
	free_qr();
	DOCK_CLEAR(&tooltip, free);
	DOCK_CLEAR(&spawn_count_env, free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	memset(&status, 0, sizeof(status));
	memset(&details, 0, sizeof(details));
}

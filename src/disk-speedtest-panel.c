/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "disk-speedtest-panel.h"
#include "dock-util.h"
#include <glib.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum disk_speedtest_phase {
	DISK_PHASE_IDLE = 0,
	DISK_PHASE_READ,
	DISK_PHASE_WRITE,
};

struct disk_speedtest_state {
	char disk_name[128];
	double read_mbps;
	double write_mbps;
	bool has_read;
	bool has_write;
	enum disk_speedtest_phase phase;
	bool running;
	bool expected_stop;
	bool pending_run;
	char error[256];
};

static const double SCALE_STOPS[] = { 500.0, 1000.0, 2500.0, 5000.0, 10000.0, 15000.0 };

static const char *const HELPER_ENV[] = {
	"HOME", "XDG_CACHE_HOME", "PATH", "TAMLINUX_BIN", "LC_ALL", "LANG", NULL
};

struct disk_panel_ui {
	atom_widget *container;
	atom_widget *body;
	atom_widget *read_canvas;
	atom_widget *write_canvas;
	void (*close_cb)(void);
};

static struct disk_speedtest_state state;
static struct disk_panel_ui *open_ui;
static pid_t child_pid = -1;
static int stdout_fd = -1;
static int stderr_fd = -1;
static int poll_timer = 0;
static uint64_t stop_deadline_ms = 0;
static GString *stdout_buf;
static GString *stderr_buf;
static bool offline_mode;
static const char *fixture_path;

static void render_panel(void);
static void start_run(void);

static double disk_speedtest_scale_max(double value)
{
	for (size_t i = 0; i < G_N_ELEMENTS(SCALE_STOPS); i++)
		if (value <= SCALE_STOPS[i])
			return SCALE_STOPS[i];
	return SCALE_STOPS[G_N_ELEMENTS(SCALE_STOPS) - 1];
}

static void disk_speedtest_format_rate(double value, bool has_value, char *buf, size_t n)
{
	if (!has_value || !isfinite(value) || value < 0.0) {
		g_strlcpy(buf, "--", n);
		return;
	}
	if (value < 10.0)
		snprintf(buf, n, "%.1f MB/s", value);
	else
		snprintf(buf, n, "%.0f MB/s", value);
}

static void sanitize_text(const char *src, char *dst, size_t n)
{
	size_t out = 0;
	if (!n)
		return;
	for (const unsigned char *p = (const unsigned char *)src; *p && out + 1 < n; p++) {
		if (*p >= 0x20 && *p != 0x7f)
			dst[out++] = (char)*p;
		else if (*p == '\t')
			dst[out++] = ' ';
	}
	while (out > 0 && dst[out - 1] == ' ')
		out--;
	dst[out] = '\0';
}

static bool disk_speedtest_parse_line(struct disk_speedtest_state *st, const char *raw)
{
	if (!st || !raw)
		return false;
	while (*raw == ' ' || *raw == '\t')
		raw++;
	if (!*raw)
		return false;

	if (g_str_has_prefix(raw, "disk ")) {
		const char *model = raw + 5;
		while (*model == ' ' || *model == '\t')
			model++;
		if (!*model)
			return false;
		sanitize_text(model, st->disk_name, sizeof(st->disk_name));
		return st->disk_name[0] != '\0';
	}

	bool is_read = g_str_has_prefix(raw, "read ");
	bool is_write = !is_read && g_str_has_prefix(raw, "write ");
	if (!is_read && !is_write)
		return false;

	const char *num = raw + (is_read ? 5 : 6);
	while (*num == ' ' || *num == '\t')
		num++;
	if (!*num)
		return false;

	char *end = NULL;
	double val = g_ascii_strtod(num, &end);
	if (end == num || !isfinite(val) || val < 0.0)
		return false;
	while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
		end++;
	if (end && *end != '\0')
		return false;

	if (is_read) {
		st->phase = DISK_PHASE_READ;
		st->read_mbps = val;
		st->has_read = true;
	} else {
		st->phase = DISK_PHASE_WRITE;
		st->write_mbps = val;
		st->has_write = true;
	}
	return true;
}

static void close_fd_watched(int *fdp)
{
	if (*fdp >= 0) {
		atom_loop_unwatch(atom_main_loop(), *fdp);
		close(*fdp);
		*fdp = -1;
	}
}

static void drain_stdout_lines(void)
{
	if (!stdout_buf)
		return;
	bool changed = false;
	char *nl = NULL;
	while ((nl = strchr(stdout_buf->str, '\n')) != NULL) {
		size_t len = (size_t)(nl - stdout_buf->str);
		g_autofree char *line = g_strndup(stdout_buf->str, len);
		g_string_erase(stdout_buf, 0, (gssize)(len + 1));
		if (disk_speedtest_parse_line(&state, line))
			changed = true;
	}
	if (changed)
		render_panel();
}

static void finish_child(int status)
{
	child_pid = -1;
	stop_deadline_ms = 0;
	if (poll_timer) {
		atom_loop_timer_cancel(atom_main_loop(), poll_timer);
		poll_timer = 0;
	}
	close_fd_watched(&stdout_fd);
	close_fd_watched(&stderr_fd);

	if (stdout_buf && stdout_buf->len > 0) {
		disk_speedtest_parse_line(&state, stdout_buf->str);
		g_string_truncate(stdout_buf, 0);
	}

	if (state.pending_run) {
		state.pending_run = false;
		state.expected_stop = false;
		if (open_ui) {
			start_run();
			return;
		}
	}

	bool failed = !state.expected_stop &&
		(!WIFEXITED(status) || WEXITSTATUS(status) != 0);
	if (failed) {
		if (stderr_buf && stderr_buf->len > 0) {
			sanitize_text(stderr_buf->str, state.error, sizeof(state.error));
		}
		if (!state.error[0])
			g_strlcpy(state.error, "Disk speed test failed", sizeof(state.error));
	}
	state.expected_stop = false;
	state.phase = DISK_PHASE_IDLE;
	state.running = false;
	if (stderr_buf)
		g_string_truncate(stderr_buf, 0);
	render_panel();
}

static bool poll_child(void *unused)
{
	(void)unused;
	if (child_pid <= 0) {
		poll_timer = 0;
		return false;
	}
	int status = 0;
	pid_t res = waitpid(child_pid, &status, WNOHANG);
	if (res == child_pid) {
		finish_child(status);
		return false;
	}
	if (res < 0 && errno == ECHILD) {
		finish_child(0);
		return false;
	}
	if (state.expected_stop && stop_deadline_ms && atom_now_ms() >= stop_deadline_ms) {
		kill(child_pid, SIGKILL);
		stop_deadline_ms = 0;
	}
	return true;
}

static void on_stdout_read(int fd, unsigned events, void *unused)
{
	(void)unused;
	if (!(events & (ATOM_FD_READ | ATOM_FD_ERROR)))
		return;
	char buf[1024];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n > 0) {
			if (!stdout_buf)
				stdout_buf = g_string_new(NULL);
			if (stdout_buf->len < 16384)
				g_string_append_len(stdout_buf, buf, n);
			drain_stdout_lines();
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			break;
		close_fd_watched(&stdout_fd);
		poll_child(NULL);
		break;
	}
}

static void on_stderr_read(int fd, unsigned events, void *unused)
{
	(void)unused;
	if (!(events & (ATOM_FD_READ | ATOM_FD_ERROR)))
		return;
	char buf[512];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n > 0) {
			if (!stderr_buf)
				stderr_buf = g_string_new(NULL);
			if (stderr_buf->len < 1024)
				g_string_append_len(stderr_buf, buf, n);
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			break;
		close_fd_watched(&stderr_fd);
		break;
	}
}

static void set_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL);
	if (flags >= 0)
		fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void run_offline_fixture(void)
{
	state.error[0] = '\0';
	state.disk_name[0] = '\0';
	state.read_mbps = 0.0;
	state.write_mbps = 0.0;
	state.has_read = false;
	state.has_write = false;
	state.phase = DISK_PHASE_IDLE;
	state.running = false;

	if (fixture_path && *fixture_path) {
		g_autofree char *raw = NULL;
		if (g_file_get_contents(fixture_path, &raw, NULL, NULL) && raw) {
			g_auto(GStrv) lines = g_strsplit(raw, "\n", -1);
			for (size_t i = 0; lines && lines[i]; i++) {
				if (g_str_has_prefix(lines[i], "error ")) {
					sanitize_text(lines[i] + 6, state.error, sizeof(state.error));
				} else {
					disk_speedtest_parse_line(&state, lines[i]);
				}
			}
		} else {
			g_strlcpy(state.error, "Fixture unreadable", sizeof(state.error));
		}
	} else {
		disk_speedtest_parse_line(&state, "disk Sample NVMe SSD");
		disk_speedtest_parse_line(&state, "read 3420");
		disk_speedtest_parse_line(&state, "write 2890");
	}
	state.phase = DISK_PHASE_IDLE;
	render_panel();
}

static void start_run(void)
{
	if (offline_mode) {
		run_offline_fixture();
		return;
	}
	if (child_pid > 0) {
		if (state.expected_stop)
			state.pending_run = true;
		return;
	}

	memset(&state, 0, sizeof(state));
	state.phase = DISK_PHASE_READ;
	state.running = true;
	if (stdout_buf)
		g_string_truncate(stdout_buf, 0);
	if (stderr_buf)
		g_string_truncate(stderr_buf, 0);

	g_autofree char *helper = dock_tam_helper("tam-disk-speedtest");
	char *argv[] = { helper ? helper : (char *)"tam-disk-speedtest", NULL };
	g_auto(GStrv) envp = dock_closed_env(HELPER_ENV);
	GPid pid = 0;
	int out_fd = -1, err_fd = -1;
	GError *err = NULL;

	if (!g_spawn_async_with_pipes(NULL, argv, envp,
	    G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
	    NULL, NULL, &pid, NULL, &out_fd, &err_fd, &err)) {
		sanitize_text(err ? err->message : "Could not launch tam-disk-speedtest",
			state.error, sizeof(state.error));
		g_clear_error(&err);
		state.phase = DISK_PHASE_IDLE;
		state.running = false;
		render_panel();
		return;
	}

	child_pid = (pid_t)pid;
	stdout_fd = out_fd;
	stderr_fd = err_fd;
	set_nonblock(stdout_fd);
	set_nonblock(stderr_fd);
	atom_loop_watch(atom_main_loop(), stdout_fd, ATOM_FD_READ, on_stdout_read, NULL);
	atom_loop_watch(atom_main_loop(), stderr_fd, ATOM_FD_READ, on_stderr_read, NULL);
	poll_timer = atom_loop_timer(atom_main_loop(), 100, poll_child, NULL);
	render_panel();
}

void disk_speedtest_start(void)
{
	const char *off = g_getenv("TAMLINUX_DISK_SPEEDTEST_OFFLINE");
	offline_mode = off && strcmp(off, "1") == 0;
	fixture_path = g_getenv("TAMLINUX_DISK_SPEEDTEST_FIXTURE");
}

void disk_speedtest_stop(void)
{
	state.pending_run = false;
	state.phase = DISK_PHASE_IDLE;
	state.running = false;
	close_fd_watched(&stdout_fd);
	close_fd_watched(&stderr_fd);
	if (child_pid > 0) {
		state.expected_stop = true;
		kill(child_pid, SIGTERM);
		stop_deadline_ms = atom_now_ms() + 2000;
		if (!poll_timer)
			poll_timer = atom_loop_timer(atom_main_loop(), 100, poll_child, NULL);
		poll_child(NULL);
	}
}

static void draw_dial(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, double value, bool has_value, bool live)
{
	atom_draw_clear(s, area);
	int side = area.w < area.h ? area.w : area.h;
	if (side < 24)
		return;

	float cx = (float)area.x + (float)area.w * 0.5f;
	float cy = (float)area.y + (float)area.h * 0.54f;
	float r = (float)side * 0.38f;
	float stroke = (float)atom_widget_px(canvas, 6);
	if (stroke < 3.0f)
		stroke = 3.0f;

	/* 240-degree sweep from 150 deg to 390 deg (in radians). */
	const double start_deg = 150.0;
	const double sweep_deg = 240.0;
	const size_t segs = 32;
	float pts[(32 + 1) * 2];

	for (size_t i = 0; i <= segs; i++) {
		double a = (start_deg + sweep_deg * (double)i / (double)segs) * (M_PI / 180.0);
		pts[i * 2] = cx + r * (float)cos(a);
		pts[i * 2 + 1] = cy + r * (float)sin(a);
	}
	atom_color track = atom_widget_color(canvas, "grid");
	atom_draw_polyline(s, pts, segs + 1, stroke, track);

	if (has_value && value > 0.0) {
		double scale = disk_speedtest_scale_max(value);
		double frac = value / scale;
		if (frac > 1.0)
			frac = 1.0;
		size_t active_segs = (size_t)lround(frac * (double)segs);
		if (active_segs < 1)
			active_segs = 1;
		atom_color accent = atom_widget_color(canvas, live ? "accent" : "fg");
		atom_draw_polyline(s, pts, active_segs + 1, stroke, accent);
		atom_draw_disc(s, pts[active_segs * 2], pts[active_segs * 2 + 1],
			stroke * 0.65f, accent);
	}
}

static void draw_read_dial(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *unused)
{
	(void)unused;
	draw_dial(canvas, s, area, state.read_mbps, state.has_read,
		state.running && state.phase == DISK_PHASE_READ);
}

static void draw_write_dial(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *unused)
{
	(void)unused;
	draw_dial(canvas, s, area, state.write_mbps, state.has_write,
		state.running && state.phase == DISK_PHASE_WRITE);
}

static void on_run_again(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (!state.running)
		start_run();
}

static void on_close(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	void (*cb)(void) = open_ui ? open_ui->close_cb : NULL;
	disk_speedtest_stop();
	if (cb)
		cb();
}

static void on_panel_destroy(atom_widget *widget, void *data)
{
	(void)widget;
	struct disk_panel_ui *ui = data;
	if (open_ui == ui)
		open_ui = NULL;
	disk_speedtest_stop();
	g_free(ui);
}

static void add_gauge_column(atom_widget *row, const char *title,
	double value, bool has_value, bool live,
	void (*draw_fn)(atom_widget *, struct atom_surface *, struct atom_rect, void *),
	atom_widget **canvas_out)
{
	atom_widget *col = atom_box_add(row, ATOM_VERTICAL);
	atom_expand(col, 1, 0);
	atom_box_padding_set(col, 6);
	atom_box_spacing_set(col, 4);

	atom_widget *lbl = atom_label_add(col, title);
	atom_style(lbl, "heading");
	atom_align(lbl, ATOM_CENTER, ATOM_CENTER);

	atom_widget *canvas = atom_canvas_add(col, draw_fn, NULL);
	if (canvas) {
		atom_min_size(canvas, 110, 96);
		atom_align(canvas, ATOM_CENTER, ATOM_CENTER);
	}
	*canvas_out = canvas;

	char rate[48];
	disk_speedtest_format_rate(value, has_value, rate, sizeof(rate));
	atom_widget *val = atom_label_add(col, rate);
	atom_style(val, live ? "accent" : "body");
	atom_align(val, ATOM_CENTER, ATOM_CENTER);
}

static void render_panel(void)
{
	if (!open_ui || !open_ui->container)
		return;
	if (open_ui->body) {
		atom_del(open_ui->body);
		open_ui->body = NULL;
		open_ui->read_canvas = NULL;
		open_ui->write_canvas = NULL;
	}

	atom_widget *col = atom_box_add(open_ui->container, ATOM_VERTICAL);
	if (!col)
		return;
	open_ui->body = col;
	atom_box_padding_set(col, 10);
	atom_box_spacing_set(col, 8);
	atom_min_size(col, 290, 0);

	const char *heading = state.disk_name[0] ? state.disk_name : "Disk Speed Test";
	atom_widget *title = atom_label_add(col, heading);
	atom_style(title, "heading");

	const char *status = "Ready";
	if (state.error[0])
		status = state.error;
	else if (state.running && state.phase == DISK_PHASE_READ)
		status = "Measuring read speed…";
	else if (state.running && state.phase == DISK_PHASE_WRITE)
		status = "Measuring write speed…";
	else if (state.has_read || state.has_write)
		status = "Measurement complete";
	atom_widget *sub = atom_label_add(col, status);
	atom_style(sub, state.error[0] ? "danger" : "muted");

	atom_separator_add(col);

	atom_widget *gauges = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(gauges, 0);
	atom_box_spacing_set(gauges, 12);
	add_gauge_column(gauges, "READ", state.read_mbps, state.has_read,
		state.running && state.phase == DISK_PHASE_READ,
		draw_read_dial, &open_ui->read_canvas);
	add_gauge_column(gauges, "WRITE", state.write_mbps, state.has_write,
		state.running && state.phase == DISK_PHASE_WRITE,
		draw_write_dial, &open_ui->write_canvas);

	atom_separator_add(col);

	atom_widget *actions = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(actions, 0);
	atom_box_spacing_set(actions, 8);
	atom_widget *again = dock_button_add(actions,
		state.running ? "Measuring…" : "Measure again", on_run_again, NULL);
	if (again)
		atom_expand(again, 1, 0);
	dock_button_add(actions, "Close", on_close, NULL);
}

bool disk_speedtest_panel(atom_widget *parent, void (*close_cb)(void))
{
	if (!parent)
		return false;
	atom_widget *wrap = atom_box_add(parent, ATOM_VERTICAL);
	if (!wrap)
		return false;
	atom_box_padding_set(wrap, 0);
	atom_box_spacing_set(wrap, 0);

	struct disk_panel_ui *ui = g_new0(struct disk_panel_ui, 1);
	ui->container = wrap;
	ui->close_cb = close_cb;
	open_ui = ui;
	atom_on(wrap, ATOM_DESTROY, on_panel_destroy, ui);

	start_run();
	return true;
}

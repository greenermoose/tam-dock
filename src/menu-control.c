/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "menu-control.h"

#include <atom/atom.h>
#include <glib.h>
#include <tam.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum { TIMEOUT_MS = 400, PEER_LIMIT = 4, ROUTE_LIMIT = 1024, PAYLOAD_LIMIT = 128 * 1024,
	REQUEST_LIMIT = PAYLOAD_LIMIT + 80, REPLY_LIMIT = 512 };

struct peer {
	int fd, timer;
	size_t len;
	char request[REQUEST_LIMIT];
};

static char *socket_path;
static int listener = -1;
static struct peer peers[PEER_LIMIT];
static dock_menu_cb menu_handler;
static bool (*open_prompt)(dock_json *, const char *);
static void (*close_menu)(void);
static dock_shell_cb shell_handler;

bool dock_menu_route_valid(const char *name)
{
	return name && *name && strlen(name) <= 256 && g_utf8_validate(name, -1, NULL) &&
		!strpbrk(name, "\t\r\n");
}

static const char *wayland_display(void)
{
	const char *display = g_getenv("WAYLAND_DISPLAY");
	return display && *display ? display : "wayland-0";
}

static char *control_path(void)
{
	char *dir = tam_runtime_dir("tam-dock");
	if (!dir)
		return NULL;
	char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, wayland_display(), -1);
	char *path = g_strdup_printf("%s/%.20s.sock", dir, digest);
	free(dir);
	g_free(digest);
	return path;
}

static bool same_user(int fd)
{
	uid_t uid;
	return tam_sock_peer_uid(fd, &uid) == 0 && uid == getuid();
}

static bool output_name_valid(const char *name)
{
	return strlen(name) < 64 && !strpbrk(name, "\t\r\n");
}

static char *compositor_path(void)
{
	const char *path = g_getenv("TAM_PANE_SOCKET");
	if (path && *path)
		return g_strdup(path);
	const char *runtime = g_getenv("XDG_RUNTIME_DIR");
	const char *display = wayland_display();
	if (!runtime || !*runtime || strchr(display, '/'))
		return NULL;
	return g_strdup_printf("%s/tam-pane/%s.sock", runtime, display);
}

static void compositor_output(bool pointer, char output[64])
{
	g_autofree char *path = compositor_path();
	if (!path)
		return;
	int fd = tam_sock_connect(path, TIMEOUT_MS);
	if (fd < 0)
		return;
	const char *command = pointer ? "cursor\n" : "tags\n";
	char line[512];
	char candidate[64] = "";
	uint64_t deadline = atom_now_ms() + TIMEOUT_MS;
	if (!same_user(fd) || send(fd, command, strlen(command), MSG_NOSIGNAL) != (ssize_t)strlen(command) ||
	    tam_sock_read_line(fd, line, sizeof(line), TIMEOUT_MS) != 2 ||
	    strcmp(line, "OK") != 0)
		goto out;
	for (size_t i = 0; i < 64 && atom_now_ms() < deadline; i++) {
		uint64_t now = atom_now_ms();
		if (now >= deadline || tam_sock_read_line(fd, line, sizeof(line), (int)(deadline - now)) < 0)
			break;
		if (strcmp(line, "END") == 0) {
			memcpy(output, candidate, sizeof(candidate));
			break;
		}
		char *save = NULL;
		char *type = strtok_r(line, "\t", &save);
		if (!type || strcmp(type, pointer ? "cursor" : "tag") != 0)
			continue;
		const char *monitor = NULL;
		bool matches = pointer;
		for (char *field = strtok_r(NULL, "\t", &save); field;
		     field = strtok_r(NULL, "\t", &save)) {
			if (g_str_has_prefix(field, "monitor="))
				monitor = field + strlen("monitor=");
			if (strcmp(field, "focused=1") == 0)
				matches = true;
		}
		if (matches && monitor) {
			g_autofree char *name = g_strcompress(monitor);
			if (output_name_valid(name))
				g_strlcpy(candidate, name, sizeof(candidate));
		}
	}
out:
	close(fd);
}

static dock_json *parse_prompt(const char *text)
{
	size_t size = strlen(text);
	if (size >= PAYLOAD_LIMIT)
		return NULL;
	dock_json *doc = dock_json_parse_n(text, size, 0);
	bool ok = dock_json_is_type(doc, DOCK_JSON_OBJECT);
	if (ok)
		return doc;
	dock_json_put(doc);
	return NULL;
}

static int send_request(const char *request, const char *failure)
{
	g_autofree char *path = control_path();
	int fd = path ? tam_sock_connect(path, TIMEOUT_MS) : -1;
	if (fd < 0) {
		fputs("tam-dock: no menu control listener on this Wayland display\n", stderr);
		return 1;
	}
	int status = 1;
	char reply[REPLY_LIMIT] = "";
	if (same_user(fd)) {
		struct timeval timeout = {.tv_usec = TIMEOUT_MS * 1000};
		if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
			while (*request) {
				ssize_t n = send(fd, request, strlen(request), MSG_NOSIGNAL);
				if (n < 0 && errno == EINTR)
					continue;
				if (n <= 0)
					break;
				request += n;
			}
			if (!*request && tam_sock_read_line(fd, reply, sizeof(reply), TIMEOUT_MS) >= 0) {
				if (strcmp(reply, "OK") == 0) {
					status = 0;
				} else if (g_str_has_prefix(reply, "OK ")) {
					puts(reply + 3);
					status = 0;
				}
			}
		}
	}
	close(fd);
	if (status) {
		if (g_str_has_prefix(reply, "ERR ") && reply[4])
			fprintf(stderr, "tam-dock: %s\n", reply + 4);
		else
			fprintf(stderr, "tam-dock: %s\n", failure);
	}
	return status;
}

int dock_menu_send(const char *route)
{
	char focused[64] = "", pointer[64] = "";
	compositor_output(false, focused);
	compositor_output(true, pointer);
	g_autofree char *request = g_strdup_printf("%s\t%s\t%s\n", route, focused, pointer);
	return send_request(request, "could not toggle the menu on the initiating output");
}

int dock_menu_send_verb(const char *verb, const char *route)
{
	if (!verb)
		return 2;
	if (strcmp(verb, "toggle") == 0)
		return dock_menu_send(route && *route ? route : "root");
	if (strcmp(verb, "close") == 0)
		return dock_menu_send_close();
	if (strcmp(verb, "refresh") == 0 || strcmp(verb, "ping") == 0 ||
	    strcmp(verb, "status") == 0) {
		g_autofree char *request = g_strdup_printf("\t%s\n", verb);
		return send_request(request, "menu control request failed");
	}
	if (strcmp(verb, "summon") == 0) {
		const char *target = route && *route ? route : "root";
		if (!dock_menu_route_valid(target))
			return 2;
		char focused[64] = "", pointer[64] = "";
		compositor_output(false, focused);
		compositor_output(true, pointer);
		g_autofree char *request = g_strdup_printf("\tsummon\t%s\t%s\t%s\n",
			target, focused, pointer);
		return send_request(request, "could not summon the menu on the initiating output");
	}
	return 2;
}

int dock_menu_send_prompt(const char *payload)
{
	dock_json *doc = parse_prompt(payload);
	if (!doc) {
		fputs("tam-dock: invalid menu prompt JSON\n", stderr);
		return 2;
	}
	const char *compact = dock_json_format(doc, DOCK_JSON_COMPACT);
	if (!compact || strlen(compact) >= PAYLOAD_LIMIT) {
		dock_json_put(doc);
		fputs("tam-dock: menu prompt is too large\n", stderr);
		return 2;
	}
	char focused[64] = "";
	compositor_output(false, focused);
	g_autofree char *request = g_strdup_printf("\topen\t%s\t%s\n", focused, compact);
	dock_json_put(doc);
	return send_request(request, "could not open menu prompt");
}

int dock_menu_send_close(void)
{
	return send_request("\tclose\n", "could not close the menu");
}

int dock_shell_send(int argc, char **argv)
{
	if (argc < 1 || argc > 3) {
		fputs("usage: tam-dock shell <method> [arg1 [arg2]]\n", stderr);
		return 2;
	}
	for (int i = 0; i < argc; i++) {
		if (!dock_menu_route_valid(argv[i])) {
			fputs("tam-dock: invalid shell control argument\n", stderr);
			return 2;
		}
	}
	char focused[64] = "";
	compositor_output(false, focused);
	GString *req = g_string_new("\tshell\t");
	g_string_append(req, focused);
	for (int i = 0; i < argc; i++) {
		g_string_append_c(req, '\t');
		g_string_append(req, argv[i]);
	}
	g_string_append_c(req, '\n');
	int rc = send_request(req->str, "shell control request failed");
	g_string_free(req, true);
	return rc;
}

static bool dispatch_request(char *request, char *reply, size_t reply_size)
{
	if (!strcmp(request, "\tclose")) {
		close_menu();
		g_strlcpy(reply, "ok", reply_size);
		return true;
	}
	if (!strcmp(request, "\tping") || !strcmp(request, "\trefresh") ||
	    !strcmp(request, "\tstatus")) {
		return menu_handler && menu_handler(request + 1, "", "", "", reply, reply_size);
	}
	if (g_str_has_prefix(request, "\tsummon\t")) {
		char *route = request + strlen("\tsummon\t");
		char *output = strchr(route, '\t');
		if (!output)
			return false;
		*output++ = 0;
		char *pointer = strchr(output, '\t');
		if (pointer)
			*pointer++ = 0;
		else
			pointer = output;
		return menu_handler && dock_menu_route_valid(route) &&
			output_name_valid(output) && output_name_valid(pointer) &&
			menu_handler("summon", route, output, pointer, reply, reply_size);
	}
	if (g_str_has_prefix(request, "\tshell\t")) {
		char *output = request + strlen("\tshell\t");
		char *rest = strchr(output, '\t');
		if (!rest)
			return false;
		*rest++ = 0;
		if (!output_name_valid(output))
			return false;
		const char *argv[3] = {NULL, NULL, NULL};
		int argc = 0;
		char *p = rest;
		while (p && argc < 3) {
			char *tab = strchr(p, '\t');
			if (tab)
				*tab++ = 0;
			if (!dock_menu_route_valid(p))
				return false;
			argv[argc++] = p;
			p = tab;
		}
		if (p || argc < 1)
			return false;
		return shell_handler && shell_handler(output, argc, argv, reply, reply_size);
	}
	if (g_str_has_prefix(request, "\topen\t")) {
		char *output = request + strlen("\topen\t");
		char *payload = strchr(output, '\t');
		if (!payload)
			return false;
		*payload++ = 0;
		if (!output_name_valid(output))
			return false;
		dock_json *doc = parse_prompt(payload);
		bool ok = doc && open_prompt(doc, output);
		dock_json_put(doc);
		return ok;
	}
	char *output = strchr(request, '\t');
	if (!output)
		return false;
	*output++ = 0;
	char *pointer = strchr(output, '\t');
	if (pointer)
		*pointer++ = 0;
	else
		pointer = output;
	return menu_handler && dock_menu_route_valid(request) &&
		output_name_valid(output) && output_name_valid(pointer) &&
		menu_handler("toggle", request, output, pointer, reply, reply_size);
}

static void accept_peers(int fd, unsigned events, void *data);

static void peer_close(struct peer *peer)
{
	atom_loop_timer_cancel(atom_main_loop(), peer->timer);
	atom_loop_unwatch(atom_main_loop(), peer->fd);
	close(peer->fd);
	*peer = (struct peer){.fd = -1};
	if (listener >= 0)
		atom_loop_watch(atom_main_loop(), listener, ATOM_FD_READ, accept_peers, NULL);
}

static bool peer_expire(void *data)
{
	peer_close(data);
	return false;
}

static void peer_read(int fd, unsigned events, void *data)
{
	struct peer *peer = data;
	if (events & ATOM_FD_READ) {
		ssize_t n = recv(fd, peer->request + peer->len, sizeof(peer->request) - peer->len, 0);
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		if (n > 0) {
			peer->len += (size_t)n;
			size_t limit = peer->request[0] == '\t' ? REQUEST_LIMIT : ROUTE_LIMIT;
			char *end = memchr(peer->request, '\n', peer->len);
			if (!end && peer->len < limit)
				return;
			bool ok = false;
			char reply[REPLY_LIMIT - 8] = "";
			if (peer->len <= limit && end == peer->request + peer->len - 1 &&
			    !memchr(peer->request, 0, peer->len)) {
				*end = 0;
				ok = dispatch_request(peer->request, reply, sizeof(reply));
			}
			char line[REPLY_LIMIT];
			int len = 0;
			if (ok && reply[0])
				len = snprintf(line, sizeof(line), "OK %s\n", reply);
			else if (ok)
				len = snprintf(line, sizeof(line), "OK\n");
			else if (reply[0])
				len = snprintf(line, sizeof(line), "ERR %s\n", reply);
			else
				len = snprintf(line, sizeof(line), "ERR\n");
			if (len > 0)
				send(fd, line, (size_t)MIN(len, (int)sizeof(line) - 1), MSG_NOSIGNAL);
		}
	}
	peer_close(peer);
}

static void accept_peers(int fd, unsigned events, void *data)
{
	(void)data;
	if (!(events & ATOM_FD_READ))
		return;
	for (size_t i = 0; i < G_N_ELEMENTS(peers); i++) {
		struct peer *peer = &peers[i];
		if (peer->fd >= 0)
			continue;
		int client = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (client < 0)
			break;
		if (!same_user(client)) {
			close(client);
			continue;
		}
		peer->fd = client;
		peer->timer = atom_loop_timer(atom_main_loop(), 3 * TIMEOUT_MS, peer_expire, peer);
		if (!peer->timer || atom_loop_watch(atom_main_loop(), client, ATOM_FD_READ,
		    peer_read, peer) != 0)
			peer_close(peer);
	}
	for (size_t i = 0; i < G_N_ELEMENTS(peers); i++)
		if (peers[i].fd < 0)
			return;
	atom_loop_unwatch(atom_main_loop(), listener);
}

bool dock_menu_listen(dock_menu_cb menu_cmd,
	bool (*prompt)(dock_json *, const char *),
	void (*close_current)(void), dock_shell_cb shell_cmd)
{
	for (size_t i = 0; i < G_N_ELEMENTS(peers); i++)
		peers[i].fd = -1;
	menu_handler = menu_cmd;
	open_prompt = prompt;
	close_menu = close_current;
	shell_handler = shell_cmd;
	socket_path = control_path();
	if (socket_path)
		listener = tam_sock_listen(socket_path, 0600, PEER_LIMIT);
	int flags = listener >= 0 ? fcntl(listener, F_GETFL) : -1;
	if (flags >= 0 && fcntl(listener, F_SETFL, flags | O_NONBLOCK) == 0 &&
	    atom_loop_watch(atom_main_loop(), listener, ATOM_FD_READ, accept_peers, NULL) == 0)
		return true;
	dock_menu_stop();
	return false;
}

void dock_menu_stop(void)
{
	if (listener >= 0) {
		for (size_t i = 0; i < G_N_ELEMENTS(peers); i++)
			if (peers[i].fd >= 0)
				peer_close(&peers[i]);
		atom_loop_unwatch(atom_main_loop(), listener);
		unlink(socket_path);
		close(listener);
		listener = -1;
	}
	g_clear_pointer(&socket_path, g_free);
}

/* A separate subscription keeps menu-control requests independent of input. */
static int desktop_fd = -1, desktop_retry;
static char desktop_line[4096];
static size_t desktop_len;
static bool desktop_ready;
static void (*desktop_click)(const char *, int, int);
static void (*desktop_changed)(void);

static void desktop_disconnect(void)
{
	if (desktop_fd < 0)
		return;
	atom_loop_unwatch(atom_main_loop(), desktop_fd);
	close(desktop_fd);
	desktop_fd = -1;
	desktop_len = 0;
	desktop_ready = false;
	desktop_click(NULL, 0, 0);
}

static bool desktop_coordinate(const char *field, const char *prefix, int *value)
{
	if (!g_str_has_prefix(field, prefix))
		return false;
	const char *number = field + strlen(prefix);
	gint64 parsed;
	if (!g_ascii_string_to_signed(number, 10, 0, INT_MAX, &parsed, NULL))
		return false;
	*value = (int)parsed;
	return true;
}

static void desktop_event(char *line)
{
	if (!desktop_ready) {
		if (!strcmp(line, "OK")) {
			desktop_ready = true;
			desktop_changed();
		} else {
			/* Older compositors reject the subscription. */
			dock_desktop_stop();
		}
		return;
	}
	if (!strcmp(line, "event\tsession.lock\tlocked=1")) {
		desktop_click(NULL, 0, 0);
		return;
	}
	if (g_str_has_prefix(line, "event\twindow.") ||
	    g_str_has_prefix(line, "event\ttag.change\t") ||
	    g_str_has_prefix(line, "event\tmonitor.") ||
	    strcmp(line, "event\tconfig.reload") == 0) {
		desktop_changed();
		return;
	}
	const char prefix[] = "event\tdesktop.click\tmonitor=";
	if (!g_str_has_prefix(line, prefix))
		return;
	char **fields = g_strsplit(line + sizeof(prefix) - 1, "\t", 4);
	int x, y;
	if (g_strv_length(fields) == 3 &&
	    desktop_coordinate(fields[1], "x=", &x) &&
	    desktop_coordinate(fields[2], "y=", &y)) {
		g_autofree char *output = g_strcompress(fields[0]);
		if (*output && output_name_valid(output))
			desktop_click(output, x, y);
	}
	g_strfreev(fields);
}

static void desktop_read(int fd, unsigned events, void *data)
{
	(void)events;
	(void)data;
	char buffer[512];
	ssize_t n = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n <= 0) {
		desktop_disconnect();
		return;
	}
	for (ssize_t i = 0; i < n && desktop_fd >= 0; i++) {
		if (buffer[i] == '\n') {
			desktop_line[desktop_len] = '\0';
			desktop_len = 0;
			desktop_event(desktop_line);
		} else if (desktop_len == sizeof(desktop_line) - 1 || buffer[i] == '\0') {
			desktop_disconnect();
		} else {
			desktop_line[desktop_len++] = buffer[i];
		}
	}
}

static bool desktop_connect(void *data)
{
	(void)data;
	if (desktop_fd >= 0)
		return true;
	g_autofree char *path = compositor_path();
	int fd = path ? tam_sock_connect(path, 5) : -1;
	if (fd < 0)
		return true;
	const char request[] = "subscribe desktop.click session.lock window.open window.close "
		"window.change tag.change monitor.add monitor.remove config.reload\n";
	if (same_user(fd) &&
	    send(fd, request, sizeof(request) - 1, MSG_DONTWAIT | MSG_NOSIGNAL) ==
		(ssize_t)(sizeof(request) - 1) &&
	    atom_loop_watch(atom_main_loop(), fd, ATOM_FD_READ, desktop_read, NULL) == 0)
		desktop_fd = fd;
	else
		close(fd);
	return true;
}

void dock_desktop_start(void (*click)(const char *, int, int), void (*changed)(void))
{
	desktop_click = click;
	desktop_changed = changed;
	desktop_connect(NULL);
	desktop_retry = atom_loop_timer(atom_main_loop(), 1000, desktop_connect, NULL);
}

void dock_desktop_stop(void)
{
	if (desktop_retry)
		atom_loop_timer_cancel(atom_main_loop(), desktop_retry);
	desktop_retry = 0;
	desktop_disconnect();
}

bool dock_compositor_focused_window(char *id_out, size_t id_size, char *app_out, size_t app_size)
{
	if (id_out && id_size)
		id_out[0] = '\0';
	if (app_out && app_size)
		app_out[0] = '\0';
	g_autofree char *path = compositor_path();
	if (!path)
		return false;
	int fd = tam_sock_connect(path, TIMEOUT_MS);
	if (fd < 0)
		return false;
	bool found = false;
	const char command[] = "windows\n";
	char line[1024];
	uint64_t deadline = atom_now_ms() + TIMEOUT_MS;
	if (!same_user(fd) ||
	    send(fd, command, sizeof(command) - 1, MSG_NOSIGNAL) != (ssize_t)(sizeof(command) - 1) ||
	    tam_sock_read_line(fd, line, sizeof(line), TIMEOUT_MS) != 2 ||
	    strcmp(line, "OK") != 0)
		goto out;
	for (size_t i = 0; i < 256 && atom_now_ms() < deadline; i++) {
		uint64_t now = atom_now_ms();
		if (now >= deadline || tam_sock_read_line(fd, line, sizeof(line), (int)(deadline - now)) < 0)
			break;
		if (strcmp(line, "END") == 0)
			break;
		char *save = NULL;
		char *type = strtok_r(line, "\t", &save);
		if (!type || strcmp(type, "window") != 0)
			continue;
		const char *id = NULL;
		const char *app = NULL;
		bool focused = false;
		for (char *field = strtok_r(NULL, "\t", &save); field;
		     field = strtok_r(NULL, "\t", &save)) {
			if (g_str_has_prefix(field, "id="))
				id = field + 3;
			else if (g_str_has_prefix(field, "app_id="))
				app = field + 7;
			else if (strcmp(field, "focused=1") == 0)
				focused = true;
		}
		if (focused) {
			if (id_out && id_size && id)
				g_strlcpy(id_out, id, id_size);
			if (app_out && app_size && app) {
				g_autofree char *decoded = g_strcompress(app);
				g_strlcpy(app_out, decoded, app_size);
			}
			found = true;
			break;
		}
	}
out:
	close(fd);
	return found;
}

bool dock_compositor_send_key(const char *combo)
{
	if (!combo || !*combo || strpbrk(combo, "\r\n\t"))
		return false;
	g_autofree char *path = compositor_path();
	if (!path)
		return false;
	int fd = tam_sock_connect(path, TIMEOUT_MS);
	if (fd < 0)
		return false;
	bool ok = false;
	g_autofree char *command = g_strdup_printf("dispatch send_key %s\n", combo);
	size_t len = strlen(command);
	char line[256];
	if (same_user(fd) &&
	    send(fd, command, len, MSG_NOSIGNAL) == (ssize_t)len &&
	    tam_sock_read_line(fd, line, sizeof(line), TIMEOUT_MS) >= 2 &&
	    strncmp(line, "OK", 2) == 0)
		ok = true;
	close(fd);
	return ok;
}

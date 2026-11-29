/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "menu-control.h"

#include <atom/atom.h>
#include <glib.h>
#include <tam.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum { TIMEOUT_MS = 400, PEER_LIMIT = 4, REQUEST_LIMIT = 386 };

struct peer {
	int fd, timer;
	size_t len;
	char request[REQUEST_LIMIT];
};

static char *socket_path;
static int listener = -1;
static struct peer peers[PEER_LIMIT];
static bool (*toggle_menu)(const char *, const char *, const char *);

bool dock_menu_route_valid(const char *name)
{
	return *name && strlen(name) <= 256 && g_utf8_validate(name, -1, NULL) &&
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

static void compositor_output(bool pointer, char output[64])
{
	const char *path = g_getenv("TAM_PANE_SOCKET");
	g_autofree char *fallback = NULL;
	if (!path || !*path) {
		const char *runtime = g_getenv("XDG_RUNTIME_DIR");
		const char *display = wayland_display();
		if (!runtime || !*runtime || strchr(display, '/'))
			return;
		fallback = g_strdup_printf("%s/tam-pane/%s.sock", runtime, display);
		path = fallback;
	}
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

int dock_menu_send(const char *route)
{
	char focused[64] = "", pointer[64] = "";
	compositor_output(false, focused);
	compositor_output(true, pointer);
	g_autofree char *path = control_path();
	int fd = path ? tam_sock_connect(path, TIMEOUT_MS) : -1;
	if (fd < 0) {
		fputs("tam-dock: no menu control listener on this Wayland display\n", stderr);
		return 1;
	}
	int status = 1;
	if (same_user(fd)) {
		char request[REQUEST_LIMIT + 1], reply[32];
		int n = snprintf(request, sizeof(request), "%s\t%s\t%s\n", route, focused, pointer);
		if (send(fd, request, (size_t)n, MSG_NOSIGNAL) == n &&
		    tam_sock_read_line(fd, reply, sizeof(reply), TIMEOUT_MS) >= 0 &&
		    strcmp(reply, "OK") == 0)
			status = 0;
	}
	close(fd);
	if (status)
		fputs("tam-dock: could not toggle the menu on the initiating output\n", stderr);
	return status;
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
			char *end = memchr(peer->request, '\n', peer->len);
			if (!end && peer->len < sizeof(peer->request))
				return;
			if (end == peer->request + peer->len - 1 &&
			    !memchr(peer->request, 0, peer->len)) {
				*end = 0;
				char *output = strchr(peer->request, '\t');
				if (output) {
					*output++ = 0;
					char *pointer = strchr(output, '\t');
					if (pointer)
						*pointer++ = 0;
					else
						pointer = output;
					bool ok = dock_menu_route_valid(peer->request) && output_name_valid(output) &&
						output_name_valid(pointer) && toggle_menu(peer->request, output, pointer);
					send(fd, ok ? "OK\n" : "ERR\n", ok ? 3 : 4, MSG_NOSIGNAL);
				}
			}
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

bool dock_menu_listen(bool (*toggle)(const char *, const char *, const char *))
{
	for (size_t i = 0; i < G_N_ELEMENTS(peers); i++)
		peers[i].fd = -1;
	toggle_menu = toggle;
	socket_path = control_path();
	if (socket_path)
		listener = tam_sock_listen(socket_path, 0600, PEER_LIMIT);
	if (listener >= 0 && fcntl(listener, F_SETFL, O_NONBLOCK) == 0 &&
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

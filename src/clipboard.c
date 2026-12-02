/* Clipboard client for the Tamlinux session (ext-data-control-v1). */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-data-control-v1-client.h"

#define SENSITIVE "x-kde-passwordManagerHint"
#define UTF8 "text/plain;charset=utf-8"

struct options {
	bool copy, primary, clear, foreground, once, sensitive, no_newline, list;
	const char *type;
	char **watch;
};

struct offer {
	struct ext_data_control_offer_v1 *proxy;
	char **types;
	size_t count;
};

struct clipboard {
	struct options options;
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_seat *seat;
	struct ext_data_control_manager_v1 *manager;
	struct ext_data_control_device_v1 *device;
	struct offer *selected;
	char *data;
	size_t length;
	bool changed, stopped, failed;
};

static int write_all(int fd, const void *bytes, size_t length)
{
	const char *data = bytes;
	while (length) {
		ssize_t n = write(fd, data, length);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		data += n;
		length -= (size_t)n;
	}
	return 0;
}

static bool text_type(const char *type)
{
	return !strncmp(type, "text/", 5) || !strcmp(type, "UTF8_STRING");
}

static void offer_destroy(struct offer *offer)
{
	if (!offer)
		return;
	ext_data_control_offer_v1_destroy(offer->proxy);
	for (size_t i = 0; i < offer->count; i++)
		free(offer->types[i]);
	free(offer->types);
	free(offer);
}

static void offered_type(void *data, struct ext_data_control_offer_v1 *proxy,
                         const char *type)
{
	(void)proxy;
	struct offer *offer = data;
	char **types = realloc(offer->types, (offer->count + 1) * sizeof(*types));
	if (!types)
		return;
	offer->types = types;
	char *name = strdup(type);
	if (name)
		offer->types[offer->count++] = name;
}

static const struct ext_data_control_offer_v1_listener offer_listener = {
	.offer = offered_type,
};

static void data_offer(void *data, struct ext_data_control_device_v1 *device,
                       struct ext_data_control_offer_v1 *proxy)
{
	(void)device;
	struct clipboard *clip = data;
	struct offer *offer = calloc(1, sizeof(*offer));
	if (!offer) {
		clip->failed = true;
		clip->stopped = true;
		return;
	}
	offer->proxy = proxy;
	ext_data_control_offer_v1_add_listener(proxy, &offer_listener, offer);
}

static void set_offer(struct clipboard *clip, struct ext_data_control_offer_v1 *proxy,
                      bool primary)
{
	struct offer *offer = proxy ? ext_data_control_offer_v1_get_user_data(proxy) : NULL;
	if (proxy && !offer)
		ext_data_control_offer_v1_destroy(proxy);
	if (clip->options.primary != primary) {
		offer_destroy(offer);
		return;
	}
	offer_destroy(clip->selected);
	clip->selected = offer;
	clip->changed = true;
}

static void selection(void *data, struct ext_data_control_device_v1 *device,
                      struct ext_data_control_offer_v1 *proxy)
{
	(void)device;
	set_offer(data, proxy, false);
}

static void primary_selection(void *data, struct ext_data_control_device_v1 *device,
                              struct ext_data_control_offer_v1 *proxy)
{
	(void)device;
	set_offer(data, proxy, true);
}

static void finished(void *data, struct ext_data_control_device_v1 *device)
{
	(void)device;
	struct clipboard *clip = data;
	clip->stopped = true;
}

static const struct ext_data_control_device_v1_listener device_listener = {
	.data_offer = data_offer,
	.selection = selection,
	.primary_selection = primary_selection,
	.finished = finished,
};

static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version)
{
	(void)version;
	struct clipboard *clip = data;
	if (!strcmp(interface, ext_data_control_manager_v1_interface.name) && !clip->manager)
		clip->manager = wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, 1);
	if (!strcmp(interface, wl_seat_interface.name) && !clip->seat)
		clip->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
}

static void global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = global,
	.global_remove = global_remove,
};

static int connect_clipboard(struct clipboard *clip)
{
	clip->display = wl_display_connect(NULL);
	if (!clip->display)
		return -1;
	clip->registry = wl_display_get_registry(clip->display);
	wl_registry_add_listener(clip->registry, &registry_listener, clip);
	if (wl_display_roundtrip(clip->display) < 0 || !clip->manager || !clip->seat)
		return -1;
	clip->device = ext_data_control_manager_v1_get_data_device(clip->manager, clip->seat);
	ext_data_control_device_v1_add_listener(clip->device, &device_listener, clip);
	return wl_display_roundtrip(clip->display) < 0 || clip->stopped || !clip->changed ? -1 : 0;
}

static void disconnect_clipboard(struct clipboard *clip)
{
	offer_destroy(clip->selected);
	if (clip->device)
		ext_data_control_device_v1_destroy(clip->device);
	if (clip->manager)
		ext_data_control_manager_v1_destroy(clip->manager);
	if (clip->seat)
		wl_seat_destroy(clip->seat);
	if (clip->registry)
		wl_registry_destroy(clip->registry);
	if (clip->display)
		wl_display_disconnect(clip->display);
}

static int relay(int input, int output)
{
	char buffer[32768];
	for (;;) {
		ssize_t n = read(input, buffer, sizeof(buffer));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return n < 0 ? -1 : 0;
		if (write_all(output, buffer, (size_t)n) < 0)
			return -1;
	}
}

static void send_data(void *data, struct ext_data_control_source_v1 *source,
                      const char *type, int32_t fd)
{
	(void)source;
	struct clipboard *clip = data;
	if (clip->stopped) {
		close(fd);
		return;
	}
	pid_t child = fork();
	if (child == 0) {
		close(wl_display_get_fd(clip->display));
		const char *bytes = !strcmp(type, SENSITIVE) ? "secret" : clip->data;
		size_t length = !strcmp(type, SENSITIVE) ? 6 : clip->length;
		_exit(write_all(fd, bytes, length) < 0);
	}
	close(fd);
	if (child < 0)
		clip->failed = true;
	else if (clip->options.once && strcmp(type, SENSITIVE))
		clip->stopped = true;
}

static void cancelled(void *data, struct ext_data_control_source_v1 *source)
{
	(void)source;
	struct clipboard *clip = data;
	clip->stopped = true;
}

static const struct ext_data_control_source_v1_listener source_listener = {
	.send = send_data,
	.cancelled = cancelled,
};

static struct ext_data_control_source_v1 *publish(struct clipboard *clip)
{
	struct ext_data_control_source_v1 *source = NULL;
	if (!clip->options.clear) {
		source = ext_data_control_manager_v1_create_data_source(clip->manager);
		ext_data_control_source_v1_add_listener(source, &source_listener, clip);
		if (clip->options.type) {
			ext_data_control_source_v1_offer(source, clip->options.type);
		} else {
			ext_data_control_source_v1_offer(source, UTF8);
			ext_data_control_source_v1_offer(source, "text/plain");
			ext_data_control_source_v1_offer(source, "UTF8_STRING");
		}
		if (clip->options.sensitive)
			ext_data_control_source_v1_offer(source, SENSITIVE);
	}
	if (clip->options.primary)
		ext_data_control_device_v1_set_primary_selection(clip->device, source);
	else
		ext_data_control_device_v1_set_selection(clip->device, source);
	return source;
}

static const char *mime_type(const struct offer *offer, const char *wanted)
{
	const char *fallback = NULL;
	if (!offer)
		return NULL;
	for (size_t i = 0; i < offer->count; i++) {
		const char *type = offer->types[i];
		if (wanted && !strcmp(wanted, type))
			return type;
		if (!wanted && !strcmp(type, UTF8))
			return type;
		if (!wanted && !strcmp(type, SENSITIVE))
			continue;
		if (!fallback && (!wanted || (!strchr(wanted, '/') &&
		                  !strncmp(type, wanted, strlen(wanted)) &&
		                  type[strlen(wanted)] == '/')))
			fallback = type;
		else if (!wanted && fallback && !text_type(fallback) && text_type(type))
			fallback = type;
	}
	return fallback;
}

static int receive(struct clipboard *clip, const char *type)
{
	int fds[2];
	if (pipe(fds) < 0)
		return -1;
	ext_data_control_offer_v1_receive(clip->selected->proxy, type, fds[1]);
	close(fds[1]);
	if (wl_display_flush(clip->display) < 0) {
		close(fds[0]);
		return -1;
	}
	return fds[0];
}

static int paste(struct clipboard *clip)
{
	const char *type = mime_type(clip->selected, clip->options.type);
	if (clip->options.list && clip->selected) {
		for (size_t i = 0; i < clip->selected->count; i++)
			puts(clip->selected->types[i]);
		return fflush(stdout);
	}
	if (!type)
		return -1;
	int fd = receive(clip, type);
	if (fd < 0)
		return -1;
	int status = relay(fd, STDOUT_FILENO);
	close(fd);
	if (status == 0 && !clip->options.no_newline && text_type(type))
		status = write_all(STDOUT_FILENO, "\n", 1);
	return status;
}

static int watch_selection(struct clipboard *clip)
{
	bool sensitive = mime_type(clip->selected, SENSITIVE) != NULL;
	const char *type = mime_type(clip->selected, clip->options.type);
	if (clip->selected && !type && !sensitive)
		return 0;
	int fd = type && !sensitive ? receive(clip, type) : open("/dev/null", O_RDONLY);
	if (fd < 0)
		return -1;
	pid_t child = fork();
	if (child == 0) {
		close(wl_display_get_fd(clip->display));
		if (dup2(fd, STDIN_FILENO) < 0)
			_exit(1);
		if (fd != STDIN_FILENO)
			close(fd);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGCHLD, SIG_DFL);
		if (setenv("CLIPBOARD_STATE", sensitive ? "sensitive" : type ? "data" : "nil", 1) < 0)
			_exit(1);
		execvp(clip->options.watch[0], clip->options.watch);
		perror(clip->options.watch[0]);
		_exit(127);
	}
	close(fd);
	return child < 0 ? -1 : 0;
}

static int read_payload(struct clipboard *clip, char **args)
{
	FILE *stream = open_memstream(&clip->data, &clip->length);
	if (!stream)
		return -1;
	int status = 0;
	if (*args) {
		for (char **arg = args; *arg; arg++)
			if (fprintf(stream, "%s%s", arg == args ? "" : " ", *arg) < 0)
				status = -1;
	} else {
		char buffer[32768];
		size_t n;
		while ((n = fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
			if (fwrite(buffer, 1, n, stream) != n) {
				status = -1;
				break;
			}
		}
		if (ferror(stdin))
			status = -1;
	}
	if (fclose(stream) < 0)
		status = -1;
	if (clip->options.no_newline && clip->length && clip->data[clip->length - 1] == '\n')
		clip->length--;
	return status;
}

static int run_clipboard(struct clipboard *clip, int ready)
{
	struct ext_data_control_source_v1 *source = NULL;
	int status = connect_clipboard(clip);
	if (status < 0)
		fprintf(stderr, "Clipboard data control unavailable for this Wayland seat\n");
	else if (clip->options.copy) {
		source = publish(clip);
		status = wl_display_roundtrip(clip->display) < 0 || clip->failed ? -1 : 0;
	} else if (!clip->options.watch) {
		status = paste(clip);
	}
	if (ready >= 0) {
		char result = status == 0 ? 'y' : 'n';
		write_all(ready, &result, 1);
		close(ready);
	}
	while (status == 0 && !clip->stopped &&
	       (clip->options.watch || (source && !clip->options.clear))) {
		if (clip->options.watch && clip->changed) {
			clip->changed = false;
			status = watch_selection(clip);
		}
		if (status == 0 && wl_display_dispatch(clip->display) < 0)
			status = -1;
	}
	if (source)
		ext_data_control_source_v1_destroy(source);
	disconnect_clipboard(clip);
	return status == 0 && !clip->failed ? 0 : 1;
}

static int background_copy(struct clipboard *clip)
{
	int ready[2];
	if (pipe(ready) < 0)
		return 1;
	pid_t child = fork();
	if (child == 0) {
		close(ready[0]);
		int null_fd = open("/dev/null", O_RDWR);
		if (setsid() < 0 || null_fd < 0 ||
		    dup2(null_fd, STDIN_FILENO) < 0 || dup2(null_fd, STDOUT_FILENO) < 0 ||
		    dup2(null_fd, STDERR_FILENO) < 0)
			_exit(1);
		if (null_fd > STDERR_FILENO)
			close(null_fd);
		_exit(run_clipboard(clip, ready[1]));
	}
	close(ready[1]);
	char result = 'n';
	ssize_t n;
	do {
		n = child < 0 ? -1 : read(ready[0], &result, 1);
	} while (n < 0 && child >= 0 && errno == EINTR);
	close(ready[0]);
	if (n == 1 && result == 'y')
		return 0;
	fprintf(stderr, "Could not publish clipboard data to the Wayland seat\n");
	return 1;
}

static void usage(bool copy)
{
	puts(copy ? "Usage: tam-copy [-p] [-t MIME] [-f] [-o] [-c] [-n] [--sensitive] [TEXT...]"
	          : "Usage: tam-paste [-p] [-t MIME] [-n] [-l] [-w COMMAND...]");
}

int main(int argc, char **argv)
{
	const char *name = strrchr(argv[0], '/');
	name = name ? name + 1 : argv[0];
	struct clipboard clip = {0};
	struct options *options = &clip.options;
	options->copy = !strcmp(name, "tam-copy") || !strcmp(name, "wl-copy");
	static const struct option flags[] = {
		{"primary", no_argument, NULL, 'p'}, {"type", required_argument, NULL, 't'},
		{"foreground", no_argument, NULL, 'f'}, {"paste-once", no_argument, NULL, 'o'},
		{"clear", no_argument, NULL, 'c'}, {"trim-newline", no_argument, NULL, 'n'},
		{"no-newline", no_argument, NULL, 'n'}, {"list-types", no_argument, NULL, 'l'},
		{"watch", required_argument, NULL, 'w'}, {"sensitive", no_argument, NULL, 's'},
		{"help", no_argument, NULL, 'h'}, {"version", no_argument, NULL, 'v'}, {0},
	};
	int flag;
	while (!options->watch &&
	       (flag = getopt_long(argc, argv, "+pt:focnlw:shv", flags, NULL)) != -1) {
		switch (flag) {
		case 'p': options->primary = true; break;
		case 't': options->type = optarg; break;
		case 'f': options->foreground = true; break;
		case 'o': options->once = true; break;
		case 'c': options->clear = true; break;
		case 'n': options->no_newline = true; break;
		case 'l': options->list = true; break;
		case 'w':
			/* getopt may return an option argument from inside its token. */
			argv[optind - 1] = optarg;
			options->watch = &argv[optind - 1];
			break;
		case 's': options->sensitive = true; break;
		case 'h': usage(options->copy); return 0;
		case 'v': printf("%s (Tamlinux) %s\n", name, DOCK_VERSION); return 0;
		default: return 2;
		}
	}
	if ((options->copy && (options->list || options->watch)) ||
	    (!options->copy && (options->foreground || options->once || options->clear ||
	                       options->sensitive || (!options->watch && optind < argc)))) {
		fprintf(stderr, "%s: invalid option or argument combination\n", name);
		return 2;
	}
	if (options->copy && !options->clear && read_payload(&clip, argv + optind) < 0) {
		fprintf(stderr, "%s: could not read clipboard data\n", name);
		free(clip.data);
		return 1;
	}
	signal(SIGCHLD, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	int result = options->copy && !options->clear && !options->foreground ?
	             background_copy(&clip) : run_clipboard(&clip, -1);
	free(clip.data);
	return result;
}

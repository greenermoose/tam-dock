/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "power-profiles.h"
#include "dock-bus.h"
#include <stdlib.h>
#include <string.h>

struct endpoint {
	const char *name;
	const char *path;
	struct dock_bus transport;
	char *owner;
	tam_dbus_id_t signal;
};

static struct endpoint endpoints[] = {
	{ .name = "org.freedesktop.UPower.PowerProfiles", .path = "/org/freedesktop/UPower/PowerProfiles" },
	{ .name = "net.hadess.PowerProfiles", .path = "/net/hadess/PowerProfiles" }
};
static struct endpoint *selected;
static struct dock_profiles current;
static void (*listeners[DOCK_PROFILE_CLIENTS])(void);
static tam_dbus_id_t fetch, change;
static bool dirty;

static int profile_rank(const char *name)
{
	static const char *const known[] = { "power-saver", "balanced", "performance" };
	for (int i = 0; i < 3; ++i)
		if (!strcmp(name, known[i]))
			return i;
	return -1;
}

static void publish(const struct dock_profiles *next)
{
	if (!memcmp(&current, next, sizeof current))
		return;
	current = *next;
	for (size_t i = 0; i < DOCK_PROFILE_CLIENTS; ++i)
		if (listeners[i])
			listeners[i]();
}

static void profiles_reply(enum tam_dbus_status status, DBusMessage *message, void *data)
{
	(void)data;
	fetch = 0;
	DBusMessageIter args, props, profile, list, row, name;
	struct dock_profiles next = {0};
	if (status != TAM_DBUS_OK || !dbus_message_iter_init(message, &args) ||
	    !dock_bus_child(&args, DBUS_TYPE_ARRAY, &props))
		goto done;
	if (dock_bus_dict(props, "ActiveProfile", &profile)) {
		const char *active = dock_bus_string(&profile);
		if (active && profile_rank(active) >= 0)
			strcpy(next.active, active);
	}
	const char *ordered[3] = {0};
	if (dock_bus_dict(props, "Profiles", &profile) && dock_bus_child(&profile, DBUS_TYPE_ARRAY, &list)) {
		for (size_t n = 0; n < 32 && dock_bus_child(&list, DBUS_TYPE_ARRAY, &row);
		     ++n, dbus_message_iter_next(&list)) {
			const char *text = dock_bus_dict(row, "Profile", &name) ? dock_bus_string(&name) : NULL;
			int rank = text ? profile_rank(text) : -1;
			if (rank >= 0)
				ordered[rank] = text;
		}
	}
	for (size_t i = 0; i < 3; ++i)
		if (ordered[i])
			strcpy(next.names[next.count++], ordered[i]);
	publish(&next);
done:
	if (dirty)
		dock_profiles_refresh();
}

void dock_profiles_refresh(void)
{
	if (!selected || !selected->owner)
		return;
	if (fetch)
		return;
	dirty = false;
	fetch = dock_bus_send(selected->transport.bus,
		dock_bus_get(selected->owner, selected->path, selected->name, NULL),
		selected->owner, "a{sv}", 2000, profiles_reply, NULL);
}

static void profile_signal(DBusMessage *message, void *data)
{
	(void)message;
	if (selected != data)
		return;
	dirty = fetch != 0;
	dock_profiles_refresh();
}

static void owner_changed(const char *owner, void *data)
{
	struct endpoint *service = data;
	bool reset = selected == service;
	if (reset) {
		tam_dbus_cancel(service->transport.bus, fetch);
		tam_dbus_cancel(service->transport.bus, change);
		fetch = change = 0;
	}
	tam_dbus_cancel(service->transport.bus, service->signal);
	free(service->owner);
	service->owner = *owner ? strdup(owner) : NULL;
	service->signal = service->owner ? tam_dbus_subscribe(service->transport.bus,
		service->owner, service->path, DOCK_PROPERTIES, "PropertiesChanged",
		service->name, profile_signal, service) : 0;
	struct endpoint *next = endpoints[0].owner ? &endpoints[0] :
		endpoints[1].owner ? &endpoints[1] : NULL;
	if (next != selected && selected) {
		tam_dbus_cancel(selected->transport.bus, fetch);
		tam_dbus_cancel(selected->transport.bus, change);
		fetch = change = 0;
	}
	reset |= next != selected;
	selected = next;
	if (reset) {
		publish(&(struct dock_profiles){0});
		dock_profiles_refresh();
	}
}

void dock_profiles_subscribe(enum dock_profile_client client, void (*changed)(void))
{
	if (listeners[client] == changed)
		return;
	listeners[client] = changed;
	for (size_t i = 0; i < 2; ++i)
		dock_bus_start(&endpoints[i].transport, DBUS_BUS_SYSTEM, endpoints[i].name,
			owner_changed, &endpoints[i]);
	changed();
}

void dock_profiles_unsubscribe(enum dock_profile_client client)
{
	listeners[client] = NULL;
	for (size_t i = 0; i < DOCK_PROFILE_CLIENTS; ++i)
		if (listeners[i])
			return;
	for (size_t i = 0; i < 2; ++i) {
		dock_bus_stop(&endpoints[i].transport);
		free(endpoints[i].owner);
		endpoints[i].owner = NULL;
		endpoints[i].signal = 0;
	}
	current = (struct dock_profiles){0};
	selected = NULL;
	fetch = change = 0;
	dirty = false;
}

const struct dock_profiles *dock_profiles_current(void)
{
	return &current;
}

static void change_done(enum tam_dbus_status status, DBusMessage *message, void *data)
{
	(void)status;
	(void)message;
	(void)data;
	change = 0;
	dirty = fetch != 0;
	dock_profiles_refresh();
}

bool dock_profiles_set(const char *profile)
{
	if (!selected || change || profile_rank(profile) < 0)
		return false;
	DBusMessage *call = dock_bus_set(selected->owner, selected->path,
		selected->name, "ActiveProfile", "s", &profile);
	if (call)
		dbus_message_set_allow_interactive_authorization(call, TRUE);
	change = dock_bus_send(selected->transport.bus, call, selected->owner,
		"", 3000, change_done, NULL);
	return change != 0;
}

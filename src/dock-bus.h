/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_BUS_H
#define DOCK_BUS_H

#include <atom/atom.h>
#include <tam_dbus.h>

#define DOCK_PROPERTIES "org.freedesktop.DBus.Properties"

struct dock_bus {
	tam_dbus_t *bus;
	DBusBusType type;
	const char *name;
	tam_dbus_owner_fn owner_changed;
	void *data;
	int retry;
	uint64_t retry_ms;
};

void dock_bus_start(struct dock_bus *service, DBusBusType type,
	const char *name, tam_dbus_owner_fn owner_changed, void *data);
void dock_bus_stop(struct dock_bus *service);

/* Consumes message. A construction or queueing failure returns zero. */
tam_dbus_id_t dock_bus_send(tam_dbus_t *bus, DBusMessage *message,
	const char *owner, const char *reply, int timeout,
	tam_dbus_reply_fn cb, void *data);

bool dock_bus_child(DBusMessageIter *from, int type, DBusMessageIter *child);
bool dock_bus_dict(DBusMessageIter dict, const char *key, DBusMessageIter *value);
const char *dock_bus_string(DBusMessageIter *iter);
bool dock_bus_bool(DBusMessageIter *iter, bool fallback);
bool dock_bus_property(DBusMessageIter dict, const char *key, bool fallback);
DBusMessage *dock_bus_get(const char *owner, const char *path,
	const char *iface, const char *key);
DBusMessage *dock_bus_set(const char *owner, const char *path,
	const char *iface, const char *key, const char *signature, const void *value);

#endif

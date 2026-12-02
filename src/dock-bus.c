/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dock-bus.h"

#include <string.h>

static bool connect_service(void *data);

static void retry_service(struct dock_bus *service)
{
	if (service->retry)
		return;
	service->retry = tam_loop_timer(atom_main_loop(), service->retry_ms,
		connect_service, service);
	if (service->retry < 0)
		service->retry = 0;
	if (service->retry_ms < 30000)
		service->retry_ms = service->retry_ms < 15000 ? service->retry_ms * 2 : 30000;
}

static void service_disconnected(void *data)
{
	struct dock_bus *service = data;
	tam_dbus_close(service->bus);
	service->bus = NULL;
	retry_service(service);
	service->owner_changed("", service->data);
}

static bool connect_service(void *data)
{
	struct dock_bus *service = data;
	service->retry = 0;
	service->bus = tam_dbus_open(atom_main_loop(), service->type,
		service_disconnected, service);
	if (!service->bus || !tam_dbus_watch_name(service->bus, service->name,
		service->owner_changed, service->data)) {
		tam_dbus_close(service->bus);
		service->bus = NULL;
		retry_service(service);
	} else {
		service->retry_ms = 1000;
	}
	return false;
}

void dock_bus_start(struct dock_bus *service, DBusBusType type,
	const char *name, tam_dbus_owner_fn owner_changed, void *data)
{
	if (!atom_main_loop() || service->bus || service->retry)
		return;
	*service = (struct dock_bus){
		.type = type, .name = name, .owner_changed = owner_changed,
		.data = data, .retry_ms = 1000
	};
	connect_service(service);
}

void dock_bus_stop(struct dock_bus *service)
{
	tam_loop_timer_cancel(atom_main_loop(), service->retry);
	tam_dbus_close(service->bus);
	*service = (struct dock_bus){0};
}

tam_dbus_id_t dock_bus_send(tam_dbus_t *bus, DBusMessage *message,
	const char *owner, const char *reply, int timeout,
	tam_dbus_reply_fn cb, void *data)
{
	if (!message)
		return 0;
	tam_dbus_id_t id = tam_dbus_call(bus, message, reply, owner, timeout, cb, data);
	dbus_message_unref(message);
	return id;
}

bool dock_bus_child(DBusMessageIter *from, int type, DBusMessageIter *child)
{
	if (dbus_message_iter_get_arg_type(from) != type)
		return false;
	dbus_message_iter_recurse(from, child);
	return true;
}

const char *dock_bus_string(DBusMessageIter *iter)
{
	int type = dbus_message_iter_get_arg_type(iter);
	const char *text = NULL;
	if (type == DBUS_TYPE_STRING || type == DBUS_TYPE_OBJECT_PATH)
		dbus_message_iter_get_basic(iter, &text);
	return text;
}

bool dock_bus_dict(DBusMessageIter dict, const char *key, DBusMessageIter *value)
{
	DBusMessageIter pair;
	for (; dock_bus_child(&dict, DBUS_TYPE_DICT_ENTRY, &pair);
	     dbus_message_iter_next(&dict)) {
		const char *name = dock_bus_string(&pair);
		if (name && !strcmp(name, key) && dbus_message_iter_next(&pair))
			return dock_bus_child(&pair, DBUS_TYPE_VARIANT, value);
	}
	return false;
}

bool dock_bus_bool(DBusMessageIter *iter, bool fallback)
{
	dbus_bool_t value;
	if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_BOOLEAN)
		return fallback;
	dbus_message_iter_get_basic(iter, &value);
	return value;
}

bool dock_bus_property(DBusMessageIter dict, const char *key, bool fallback)
{
	DBusMessageIter value;
	return dock_bus_dict(dict, key, &value) ? dock_bus_bool(&value, fallback) : fallback;
}

DBusMessage *dock_bus_get(const char *owner, const char *path,
	const char *iface, const char *key)
{
	DBusMessage *message = dbus_message_new_method_call(owner, path, DOCK_PROPERTIES,
		key ? "Get" : "GetAll");
	if (!message)
		return NULL;
	bool ok = key ? dbus_message_append_args(message, DBUS_TYPE_STRING, &iface,
		DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID) :
		dbus_message_append_args(message, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID);
	if (ok)
		return message;
	dbus_message_unref(message);
	return NULL;
}

DBusMessage *dock_bus_set(const char *owner, const char *path,
	const char *iface, const char *key, const char *signature, const void *value)
{
	DBusMessage *message = dbus_message_new_method_call(owner, path, DOCK_PROPERTIES, "Set");
	if (!message)
		return NULL;
	DBusMessageIter args, variant = DBUS_MESSAGE_ITER_INIT_CLOSED;
	dbus_message_iter_init_append(message, &args);
	if (dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &iface) &&
	    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &key) &&
	    dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT, signature, &variant) &&
	    dbus_message_iter_append_basic(&variant, signature[0], value) &&
	    dbus_message_iter_close_container(&args, &variant))
		return message;
	dbus_message_iter_abandon_container_if_open(&args, &variant);
	dbus_message_unref(message);
	return NULL;
}

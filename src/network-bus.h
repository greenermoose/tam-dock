/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_NETWORK_BUS_H
#define DOCK_NETWORK_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define DOCK_WIFI_LIMIT 64
#define DOCK_NM_PATH 256

enum dock_wifi_security {
	DOCK_WIFI_OPEN, DOCK_WIFI_OWE, DOCK_WIFI_PSK, DOCK_WIFI_SAE, DOCK_WIFI_OTHER
};

struct dock_wifi_ap {
	char path[DOCK_NM_PATH];
	char profile[DOCK_NM_PATH];
	uint8_t ssid[32];
	size_t ssid_len;
	enum dock_wifi_security security;
	uint32_t frequency;
	uint32_t key_management;
	uint8_t strength;
	bool connected;
};
struct dock_wifi_state {
	bool available, radio, station;
	size_t count;
	char interface[64];
	struct dock_wifi_ap aps[DOCK_WIFI_LIMIT];
};

void network_bus_start(void (*changed)(const struct dock_wifi_state *));
void network_bus_stop(void);
void network_bus_refresh(bool scan);
bool network_bus_scanning(void);
bool network_bus_toggle(bool radio);
bool network_bus_action(const struct dock_wifi_ap *ap, const char *operation,
	const char *password, void (*done)(bool));

#endif

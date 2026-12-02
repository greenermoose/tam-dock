/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_POWER_PROFILES_H
#define DOCK_POWER_PROFILES_H

#include <stdbool.h>
#include <stddef.h>

enum dock_profile_client { DOCK_PROFILE_POWER, DOCK_PROFILE_SYSINFO, DOCK_PROFILE_CLIENTS };
struct dock_profiles {
	char active[32];
	char names[3][32];
	size_t count;
};

void dock_profiles_subscribe(enum dock_profile_client client, void (*changed)(void));
void dock_profiles_unsubscribe(enum dock_profile_client client);
const struct dock_profiles *dock_profiles_current(void);
void dock_profiles_refresh(void);
bool dock_profiles_set(const char *profile);

#endif

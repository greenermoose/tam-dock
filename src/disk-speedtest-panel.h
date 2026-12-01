/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_DISK_SPEEDTEST_PANEL_H
#define DOCK_DISK_SPEEDTEST_PANEL_H

#include <atom/atom.h>
#include <stdbool.h>
#include <stddef.h>

#define DISK_SPEEDTEST_ID "tamlinux.disk-speedtest"

void disk_speedtest_start(void);
void disk_speedtest_stop(void);
bool disk_speedtest_panel(atom_widget *parent, void (*close_cb)(void));

#endif

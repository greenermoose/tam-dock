/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_WEATHER_WIDGET_H
#define DOCK_WEATHER_WIDGET_H
#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define WEATHER_ID "fred.weather"
void weather_start(void (*changed)(void));
void weather_stop(void);
void weather_update(json_object *settings, bool enabled);
void weather_refresh(void);
void weather_notify(void);
const char *weather_label(void);
const char *weather_tooltip(void);
bool weather_panel(atom_widget *parent, void (*close_cb)(void));
/* The reported area: name and region point into the current report and
 * stay valid until the next weather change; copy them. Coordinates may be
 * NAN. False when there is no report. */
bool weather_area(const char **name, const char **region, double *lat, double *lon);

#endif
